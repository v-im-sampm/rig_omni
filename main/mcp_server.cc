/*
 * MCP Server Implementation
 * Reference: https://modelcontextprotocol.io/specification/2024-11-05
 */

#include "mcp_server.h"
#include <esp_log.h>
#include <esp_app_desc.h>
#include <esp_timer.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <esp_pthread.h>

#include "application.h"
#include "display.h"
#include "oled_display.h"
#include "assets/lang_config.h"
#include "board.h"
#include "settings.h"
#include "lvgl_theme.h"
#include "lvgl_display.h"

#define TAG "MCP"

McpServer::McpServer() {
}

McpServer::~McpServer() {
    for (auto tool : tools_) {
        delete tool;
    }
    tools_.clear();
}

void McpServer::AddCommonTools() {
    // *Important* To speed up the response time, we add the common tools to the beginning of
    // the tools list to utilize the prompt cache.
    // **重要** 为了提升响应速度，我们把常用的工具放在前面，利用 prompt cache 的特性。

    // Backup the original tools list and restore it after adding the common tools.
    auto original_tools = std::move(tools_);
    auto& board = Board::GetInstance();

    // Do not add custom tools here.
    // Custom tools must be added in the board's InitializeTools function.

    AddTool("self.get_device_status",
        "Provides the real-time information of the device, including the current status of the audio speaker, screen, battery, network, etc.\n"
        "Use this tool for: \n"
        "1. Answering questions about current condition (e.g. what is the current volume of the audio speaker? what is the battery level? is the device charging?)\n"
        "2. As the first step to control the device (e.g. turn up / down the volume of the audio speaker, etc.)",
        PropertyList(),
        [&board](const PropertyList& properties) -> ReturnValue {
            return board.GetDeviceStatusJson();
        });

    AddTool("self.audio_speaker.set_volume", 
        "Set the volume of the audio speaker. If the current volume is unknown, you must call `self.get_device_status` tool first and then call this tool.",
        PropertyList({
            Property("volume", kPropertyTypeInteger, 0, 100)
        }), 
        [&board](const PropertyList& properties) -> ReturnValue {
            auto codec = board.GetAudioCodec();
            codec->SetOutputVolume(properties["volume"].value<int>());
            return true;
        });
    
    auto backlight = board.GetBacklight();
    if (backlight) {
        AddTool("self.screen.set_brightness",
            "Set the brightness of the screen.",
            PropertyList({
                Property("brightness", kPropertyTypeInteger, 0, 100)
            }),
            [backlight](const PropertyList& properties) -> ReturnValue {
                uint8_t brightness = static_cast<uint8_t>(properties["brightness"].value<int>());
                backlight->SetBrightness(brightness, true);
                return true;
            });
    }

#ifdef HAVE_LVGL
    auto display = board.GetDisplay();
    if (display && display->GetTheme() != nullptr) {
        AddTool("self.screen.set_theme",
            "Set the theme of the screen. The theme can be `light` or `dark`.",
            PropertyList({
                Property("theme", kPropertyTypeString)
            }),
            [display](const PropertyList& properties) -> ReturnValue {
                auto theme_name = properties["theme"].value<std::string>();
                auto& theme_manager = LvglThemeManager::GetInstance();
                auto theme = theme_manager.GetTheme(theme_name);
                if (theme != nullptr) {
                    display->SetTheme(theme);
                    return true;
                }
                return false;
            });
    }
#endif
    auto camera = board.GetCamera();
    if (camera) {
        AddTool("self.camera.take_photo",
            "拍照并识别内容。当用户让你看某样东西、识别物体、看看这是什么时调用此工具，仅用于需要AI分析照片内容的场景\n"
            "Take a photo and explain it. Use this tool ONLY when user asks to see/identify/analyze something.\n"
            "Args:\n"
            "  `question`: 关于照片的问题 / The question about the photo.\n"
            "Return:\n"
            "  照片分析结果 / Photo analysis result.",
            PropertyList({
                Property("question", kPropertyTypeString)
            }),
            [camera](const PropertyList& properties) -> ReturnValue {
                // Lower the priority to do the camera capture
                TaskPriorityReset priority_reset(1);

                if (!camera->Capture()) {
                    throw std::runtime_error("Failed to capture photo");
                }
                auto question = properties["question"].value<std::string>();
                return camera->Explain(question);
            });

        AddTool("self.camera.preview",
            "拍照并显示到屏幕。当用户说拍张照、拍个照片、拍一张照片、给我拍张照、看看摄像头、拍照时调用此工具，仅用于拍照显示不需要AI分析的场景\n"
            "Take a photo and display on screen without AI analysis. Use this when user just wants to take a photo.\n"
            "Return:\n"
            "  true if captured successfully.",
            PropertyList(),
            [camera](const PropertyList& properties) -> ReturnValue {
                // Lower the priority to do the camera capture
                TaskPriorityReset priority_reset(1);

                if (!camera->Capture()) {
                    throw std::runtime_error("Failed to capture photo");
                }
                // 预览模式无需上传，立即归还帧缓冲防止相机缓冲区耗尽
                camera->ReleaseFrame();
                return true;
            });
    }

    // Power mode control
    AddTool("self.set_power_mode",
        "设置设备的电源模式。当用户说要省电、低功耗、高性能、不要休眠、开启休眠等时调用此工具。\n"
        "Set the power mode of the device.\n"
        "Args:\n"
        "  `mode`: Power mode - `performance`(高性能，禁用自动休眠), `balanced`(平衡), `low_power`(省电，启用自动休眠)\n"
        "Return:\n"
        "  当前生效的电源模式 / The current power mode applied.",
        PropertyList({
            Property("mode", kPropertyTypeString)
        }),
        [&board](const PropertyList& properties) -> ReturnValue {
            auto mode = properties["mode"].value<std::string>();
            
            PowerSaveLevel level;
            bool sleep_enabled;
            std::string mode_name;
            
            if (mode == "performance") {
                level = PowerSaveLevel::PERFORMANCE;
                sleep_enabled = false;
                mode_name = "performance";
            } else if (mode == "balanced") {
                level = PowerSaveLevel::BALANCED;
                sleep_enabled = true;
                mode_name = "balanced";
            } else if (mode == "low_power") {
                level = PowerSaveLevel::LOW_POWER;
                sleep_enabled = true;
                mode_name = "low_power";
            } else {
                throw std::runtime_error("Invalid power mode: " + mode + ". Must be 'performance', 'balanced', or 'low_power'");
            }
            
            // Set WiFi power save level
            board.SetPowerSaveLevel(level);
            
            // Persist power mode and sleep mode setting to NVS
            Settings settings("wifi", true);
            settings.SetString("power_mode", mode_name);
            settings.SetBool("sleep_mode", sleep_enabled);
            
            ESP_LOGI("McpServer", "Power mode set to: %s (sleep_mode=%d)", mode_name.c_str(), sleep_enabled);
            return std::string("Power mode set to: " + mode_name);
        });

    // Power off / deep sleep: 延迟 3 秒执行，让本轮 TTS 告别语播完再睡
    AddTool("self.power_off",
        "关闭设备电源并进入深度睡眠。当用户说关机、关闭设备、去睡觉、休眠、深度睡眠 等时调用此工具。\n"
        "Power off the device and enter deep sleep (wake by touch).\n"
        "Return:\n"
        "  关机确认信息 / Shutdown confirmation.",
        PropertyList(),
        [&board](const PropertyList& properties) -> ReturnValue {
            static bool power_off_scheduled = false;
            if (power_off_scheduled) {
                return std::string("Shutdown already scheduled");
            }
            power_off_scheduled = true;
            esp_timer_create_args_t timer_args = {
                .callback = [](void* ctx) {
                    static_cast<Board*>(ctx)->EnterDeepSleep();
                },
                .arg = &board,
                .dispatch_method = ESP_TIMER_TASK,
                .name = "power_off",
            };
            esp_timer_handle_t power_off_timer = nullptr;
            if (esp_timer_create(&timer_args, &power_off_timer) != ESP_OK ||
                esp_timer_start_once(power_off_timer, 3 * 1000000ULL) != ESP_OK) {
                power_off_scheduled = false;
                throw std::runtime_error("Failed to schedule power off");
            }
            ESP_LOGI("McpServer", "Deep sleep scheduled in 3 seconds");
            return std::string("Powering off in 3 seconds");
        });

    // Language control
    AddTool("self.set_language",
        "Set the device display and voice language.\n"
        "Args:\n"
        "  `language`: Language code - `zh-CN` (Simplified Chinese) or `en-US` (English)\n"
        "Return:\n"
        "  The current language code applied.",
        PropertyList({
            Property("language", kPropertyTypeString)
        }),
        [](const PropertyList& properties) -> ReturnValue {
            auto lang = properties["language"].value<std::string>();
            if (lang == "en-US") {
                Lang::SetLanguage(Lang::Code::en_US);
                return std::string("Language set to: en-US");
            } else if (lang == "zh-CN") {
                Lang::SetLanguage(Lang::Code::zh_CN);
                return std::string("Language set to: zh-CN");
            } else {
                throw std::runtime_error("Unsupported language: " + lang + ". Supported: zh-CN, en-US");
            }
        }
    );

    // Restore the original tools list to the end of the tools list
    tools_.insert(tools_.end(), original_tools.begin(), original_tools.end());
}

void McpServer::AddUserOnlyTools() {
    // System tools
    AddUserOnlyTool("self.get_system_info",
        "Get the system information",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            auto& board = Board::GetInstance();
            return board.GetSystemInfoJson();
        });

    AddUserOnlyTool("self.reboot", "Reboot the system",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            auto& app = Application::GetInstance();
            app.Schedule([&app]() {
                ESP_LOGW(TAG, "User requested reboot");
                vTaskDelay(pdMS_TO_TICKS(1000));

                app.Reboot();
            });
            return true;
        });

    // AEC mode control
    AddUserOnlyTool("self.set_aec", "Enable or disable server-side AEC (Acoustic Echo Cancellation). Changes take effect immediately and persist across reboots.",
        PropertyList({
            Property("enable", kPropertyTypeInteger, 0, 0, 1)
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            auto& app = Application::GetInstance();
            int enable = properties["enable"].value<int>();
            AecMode mode = enable ? kAecOnServerSide : kAecOff;
            app.SetAecMode(mode);
            return std::string(enable ? "AEC enabled" : "AEC disabled");
        });

    // Firmware upgrade
    AddUserOnlyTool("self.upgrade_firmware", "Upgrade firmware from a specific URL. This will download and install the firmware, then reboot the device.",
        PropertyList({
            Property("url", kPropertyTypeString, "The URL of the firmware binary file to download and install")
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            auto url = properties["url"].value<std::string>();
            ESP_LOGI(TAG, "User requested firmware upgrade from URL: %s", url.c_str());
            
            auto& app = Application::GetInstance();
            app.Schedule([url, &app]() {
                bool success = app.UpgradeFirmware(url);
                if (!success) {
                    ESP_LOGE(TAG, "Firmware upgrade failed");
                }
            });
            
            return true;
        });

    // Display control
#ifdef HAVE_LVGL
    auto display = dynamic_cast<LvglDisplay*>(Board::GetInstance().GetDisplay());
    if (display) {
        AddUserOnlyTool("self.screen.get_info", "Information about the screen, including width, height, etc.",
            PropertyList(),
            [display](const PropertyList& properties) -> ReturnValue {
                cJSON *json = cJSON_CreateObject();
                cJSON_AddNumberToObject(json, "width", display->width());
                cJSON_AddNumberToObject(json, "height", display->height());
                if (dynamic_cast<OledDisplay*>(display)) {
                    cJSON_AddBoolToObject(json, "monochrome", true);
                } else {
                    cJSON_AddBoolToObject(json, "monochrome", false);
                }
                return json;
            });

#if CONFIG_LV_USE_SNAPSHOT
        AddUserOnlyTool("self.screen.snapshot", "Snapshot the screen and upload it to a specific URL",
            PropertyList({
                Property("url", kPropertyTypeString),
                Property("quality", kPropertyTypeInteger, 80, 1, 100)
            }),
            [display](const PropertyList& properties) -> ReturnValue {
                auto url = properties["url"].value<std::string>();
                auto quality = properties["quality"].value<int>();

                std::string jpeg_data;
                if (!display->SnapshotToJpeg(jpeg_data, quality)) {
                    throw std::runtime_error("Failed to snapshot screen");
                }

                ESP_LOGI(TAG, "Upload snapshot %u bytes to %s", jpeg_data.size(), url.c_str());
                
                // 构造multipart/form-data请求体
                std::string boundary = "----ESP32_SCREEN_SNAPSHOT_BOUNDARY";
                
                auto http = Board::GetInstance().GetNetwork()->CreateHttp(3);
                http->SetHeader("Content-Type", "multipart/form-data; boundary=" + boundary);
                if (!http->Open("POST", url)) {
                    throw std::runtime_error("Failed to open URL: " + url);
                }
                {
                    // 文件字段头部
                    std::string file_header;
                    file_header += "--" + boundary + "\r\n";
                    file_header += "Content-Disposition: form-data; name=\"file\"; filename=\"screenshot.jpg\"\r\n";
                    file_header += "Content-Type: image/jpeg\r\n";
                    file_header += "\r\n";
                    http->Write(file_header.c_str(), file_header.size());
                }

                // JPEG数据
                http->Write((const char*)jpeg_data.data(), jpeg_data.size());

                {
                    // multipart尾部
                    std::string multipart_footer;
                    multipart_footer += "\r\n--" + boundary + "--\r\n";
                    http->Write(multipart_footer.c_str(), multipart_footer.size());
                }
                http->Write("", 0);

                if (http->GetStatusCode() != 200) {
                    throw std::runtime_error("Unexpected status code: " + std::to_string(http->GetStatusCode()));
                }
                std::string result = http->ReadAll();
                http->Close();
                ESP_LOGI(TAG, "Snapshot screen result: %s", result.c_str());
                return true;
            });
        
        AddUserOnlyTool("self.screen.preview_image", "Preview an image on the screen",
            PropertyList({
                Property("url", kPropertyTypeString)
            }),
            [display](const PropertyList& properties) -> ReturnValue {
                auto url = properties["url"].value<std::string>();
                auto http = Board::GetInstance().GetNetwork()->CreateHttp(3);

                if (!http->Open("GET", url)) {
                    throw std::runtime_error("Failed to open URL: " + url);
                }
                int status_code = http->GetStatusCode();
                if (status_code != 200) {
                    throw std::runtime_error("Unexpected status code: " + std::to_string(status_code));
                }

                size_t content_length = http->GetBodyLength();
                char* data = (char*)heap_caps_malloc(content_length, MALLOC_CAP_8BIT);
                if (data == nullptr) {
                    throw std::runtime_error("Failed to allocate memory for image: " + url);
                }
                size_t total_read = 0;
                while (total_read < content_length) {
                    int ret = http->Read(data + total_read, content_length - total_read);
                    if (ret < 0) {
                        heap_caps_free(data);
                        throw std::runtime_error("Failed to download image: " + url);
                    }
                    if (ret == 0) {
                        break;
                    }
                    total_read += ret;
                }
                http->Close();

                auto image = std::make_unique<LvglAllocatedImage>(data, content_length);
                display->SetPreviewImage(std::move(image));
                return true;
            });
#endif // CONFIG_LV_USE_SNAPSHOT
    }
#endif // HAVE_LVGL

    // Assets download url
    auto& assets = Assets::GetInstance();
    if (assets.partition_valid()) {
        AddUserOnlyTool("self.assets.set_download_url", "Set the download url for the assets",
            PropertyList({
                Property("url", kPropertyTypeString)
            }),
            [](const PropertyList& properties) -> ReturnValue {
                auto url = properties["url"].value<std::string>();
                Settings settings("assets", true);
                settings.SetString("download_url", url);
                return true;
            });
    }
}

void McpServer::AddTool(McpTool* tool) {
    // Prevent adding duplicate tools
    if (std::find_if(tools_.begin(), tools_.end(), [tool](const McpTool* t) { return t->name() == tool->name(); }) != tools_.end()) {
        ESP_LOGW(TAG, "Tool %s already added", tool->name().c_str());
        return;
    }

    ESP_LOGI(TAG, "Add tool: %s%s", tool->name().c_str(), tool->user_only() ? " [user]" : "");
    tools_.push_back(tool);
}

void McpServer::AddTool(const std::string& name, const std::string& description, const PropertyList& properties, std::function<ReturnValue(const PropertyList&)> callback) {
    AddTool(new McpTool(name, description, properties, callback));
}

void McpServer::AddUserOnlyTool(const std::string& name, const std::string& description, const PropertyList& properties, std::function<ReturnValue(const PropertyList&)> callback) {
    auto tool = new McpTool(name, description, properties, callback);
    tool->set_user_only(true);
    AddTool(tool);
}

void McpServer::ParseMessage(const std::string& message) {
    cJSON* json = cJSON_Parse(message.c_str());
    if (json == nullptr) {
        ESP_LOGE(TAG, "Failed to parse MCP message: %s", message.c_str());
        return;
    }
    ParseMessage(json);
    cJSON_Delete(json);
}

void McpServer::ParseCapabilities(const cJSON* capabilities) {
    auto vision = cJSON_GetObjectItem(capabilities, "vision");
    if (cJSON_IsObject(vision)) {
        auto url = cJSON_GetObjectItem(vision, "url");
        auto token = cJSON_GetObjectItem(vision, "token");
        if (cJSON_IsString(url)) {
            auto camera = Board::GetInstance().GetCamera();
            if (camera) {
                std::string url_str = std::string(url->valuestring);
                std::string token_str;
                if (cJSON_IsString(token)) {
                    token_str = std::string(token->valuestring);
                }
                camera->SetExplainUrl(url_str, token_str);
            }
        }
    }
}

void McpServer::ParseMessage(const cJSON* json) {
    // Check JSONRPC version
    auto version = cJSON_GetObjectItem(json, "jsonrpc");
    if (version == nullptr || !cJSON_IsString(version) || strcmp(version->valuestring, "2.0") != 0) {
        ESP_LOGE(TAG, "Invalid JSONRPC version: %s", version ? version->valuestring : "null");
        return;
    }
    
    // Check method
    auto method = cJSON_GetObjectItem(json, "method");
    if (method == nullptr || !cJSON_IsString(method)) {
        ESP_LOGE(TAG, "Missing method");
        return;
    }
    
    auto method_str = std::string(method->valuestring);
    if (method_str.find("notifications") == 0) {
        return;
    }
    
    // Check params
    auto params = cJSON_GetObjectItem(json, "params");
    if (params != nullptr && !cJSON_IsObject(params)) {
        ESP_LOGE(TAG, "Invalid params for method: %s", method_str.c_str());
        return;
    }

    auto id = cJSON_GetObjectItem(json, "id");
    if (id == nullptr || !cJSON_IsNumber(id)) {
        ESP_LOGE(TAG, "Invalid id for method: %s", method_str.c_str());
        return;
    }
    auto id_int = id->valueint;
    
    if (method_str == "initialize") {
        if (cJSON_IsObject(params)) {
            auto capabilities = cJSON_GetObjectItem(params, "capabilities");
            if (cJSON_IsObject(capabilities)) {
                ParseCapabilities(capabilities);
            }
        }
        auto app_desc = esp_app_get_description();
        std::string message = "{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"" BOARD_NAME "\",\"version\":\"";
        message += app_desc->version;
        message += "\"}}";
        ReplyResult(id_int, message);
    } else if (method_str == "tools/list") {
        std::string cursor_str = "";
        bool list_user_only_tools = false;
        if (params != nullptr) {
            auto cursor = cJSON_GetObjectItem(params, "cursor");
            if (cJSON_IsString(cursor)) {
                cursor_str = std::string(cursor->valuestring);
            }
            auto with_user_tools = cJSON_GetObjectItem(params, "withUserTools");
            if (cJSON_IsBool(with_user_tools)) {
                list_user_only_tools = with_user_tools->valueint == 1;
            }
        }
        GetToolsList(id_int, cursor_str, list_user_only_tools);
    } else if (method_str == "tools/call") {
        if (!cJSON_IsObject(params)) {
            ESP_LOGE(TAG, "tools/call: Missing params");
            ReplyError(id_int, "Missing params");
            return;
        }
        auto tool_name = cJSON_GetObjectItem(params, "name");
        if (!cJSON_IsString(tool_name)) {
            ESP_LOGE(TAG, "tools/call: Missing name");
            ReplyError(id_int, "Missing name");
            return;
        }
        auto tool_arguments = cJSON_GetObjectItem(params, "arguments");
        if (tool_arguments != nullptr && !cJSON_IsObject(tool_arguments)) {
            ESP_LOGE(TAG, "tools/call: Invalid arguments");
            ReplyError(id_int, "Invalid arguments");
            return;
        }
        DoToolCall(id_int, std::string(tool_name->valuestring), tool_arguments);
    } else {
        ESP_LOGE(TAG, "Method not implemented: %s", method_str.c_str());
        ReplyError(id_int, "Method not implemented: " + method_str);
    }
}

void McpServer::ReplyResult(int id, const std::string& result) {
    std::string payload = "{\"jsonrpc\":\"2.0\",\"id\":";
    payload += std::to_string(id) + ",\"result\":";
    payload += result;
    payload += "}";
    Application::GetInstance().SendMcpMessage(payload);
}

void McpServer::ReplyError(int id, const std::string& message) {
    std::string payload = "{\"jsonrpc\":\"2.0\",\"id\":";
    payload += std::to_string(id);
    payload += ",\"error\":{\"message\":\"";
    payload += message;
    payload += "\"}}";
    Application::GetInstance().SendMcpMessage(payload);
}

void McpServer::GetToolsList(int id, const std::string& cursor, bool list_user_only_tools) {
    const int max_payload_size = 8000;
    std::string json = "{\"tools\":[";
    
    bool found_cursor = cursor.empty();
    auto it = tools_.begin();
    std::string next_cursor = "";
    
    while (it != tools_.end()) {
        // 如果我们还没有找到起始位置，继续搜索
        if (!found_cursor) {
            if ((*it)->name() == cursor) {
                found_cursor = true;
            } else {
                ++it;
                continue;
            }
        }

        if (!list_user_only_tools && (*it)->user_only()) {
            ++it;
            continue;
        }
        
        // 添加tool前检查大小
        std::string tool_json = (*it)->to_json() + ",";
        if (json.length() + tool_json.length() + 30 > max_payload_size) {
            // 如果添加这个tool会超出大小限制，设置next_cursor并退出循环
            next_cursor = (*it)->name();
            break;
        }
        
        json += tool_json;
        ++it;
    }
    
    if (json.back() == ',') {
        json.pop_back();
    }
    
    if (json.back() == '[' && !tools_.empty()) {
        // 如果没有添加任何tool，返回错误
        ESP_LOGE(TAG, "tools/list: Failed to add tool %s because of payload size limit", next_cursor.c_str());
        ReplyError(id, "Failed to add tool " + next_cursor + " because of payload size limit");
        return;
    }

    if (next_cursor.empty()) {
        json += "]}";
    } else {
        json += "],\"nextCursor\":\"" + next_cursor + "\"}";
    }
    
    ReplyResult(id, json);
}

void McpServer::DoToolCall(int id, const std::string& tool_name, const cJSON* tool_arguments) {
    auto tool_iter = std::find_if(tools_.begin(), tools_.end(), 
                                 [&tool_name](const McpTool* tool) { 
                                     return tool->name() == tool_name; 
                                 });
    
    if (tool_iter == tools_.end()) {
        ESP_LOGE(TAG, "tools/call: Unknown tool: %s", tool_name.c_str());
        ReplyError(id, "Unknown tool: " + tool_name);
        return;
    }

    PropertyList arguments = (*tool_iter)->properties();
    try {
        for (auto& argument : arguments) {
            bool found = false;
            if (cJSON_IsObject(tool_arguments)) {
                auto value = cJSON_GetObjectItem(tool_arguments, argument.name().c_str());
                if (argument.type() == kPropertyTypeBoolean && cJSON_IsBool(value)) {
                    argument.set_value<bool>(value->valueint == 1);
                    found = true;
                } else if (argument.type() == kPropertyTypeInteger && cJSON_IsNumber(value)) {
                    argument.set_value<int>(value->valueint);
                    found = true;
                } else if (argument.type() == kPropertyTypeString && cJSON_IsString(value)) {
                    argument.set_value<std::string>(value->valuestring);
                    found = true;
                }
            }

            if (!argument.has_default_value() && !found) {
                ESP_LOGE(TAG, "tools/call: Missing valid argument: %s", argument.name().c_str());
                ReplyError(id, "Missing valid argument: " + argument.name());
                return;
            }
        }
    } catch (const std::exception& e) {
        ESP_LOGE(TAG, "tools/call: %s", e.what());
        ReplyError(id, e.what());
        return;
    }

    // Use main thread to call the tool
    auto& app = Application::GetInstance();
    app.Schedule([this, id, tool_iter, arguments = std::move(arguments)]() {
        try {
            ReplyResult(id, (*tool_iter)->Call(arguments));
        } catch (const std::exception& e) {
            ESP_LOGE(TAG, "tools/call: %s", e.what());
            ReplyError(id, e.what());
        }
    });
}

namespace {

std::string SanitizeMcpToolName(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

std::string PrintAndDeleteJson(cJSON* obj) {
    if (!obj) {
        return "{}";
    }
    char* str = cJSON_PrintUnformatted(obj);
    std::string out = str ? str : "{}";
    if (str) {
        cJSON_free(str);
    }
    cJSON_Delete(obj);
    return out;
}

cJSON* MakeJsonRpcErrorObj(const cJSON* id, int code, const std::string& message) {
    cJSON* resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
    if (id != nullptr) {
        cJSON_AddItemToObject(resp, "id", cJSON_Duplicate(id, 1));
    } else {
        cJSON_AddNullToObject(resp, "id");
    }
    cJSON* err = cJSON_CreateObject();
    cJSON_AddNumberToObject(err, "code", code);
    cJSON_AddStringToObject(err, "message", message.c_str());
    cJSON_AddItemToObject(resp, "error", err);
    return resp;
}

cJSON* MakeJsonRpcResultObj(const cJSON* id, cJSON* result_obj) {
    cJSON* resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
    if (id != nullptr) {
        cJSON_AddItemToObject(resp, "id", cJSON_Duplicate(id, 1));
    } else {
        cJSON_AddNullToObject(resp, "id");
    }
    cJSON_AddItemToObject(resp, "result", result_obj ? result_obj : cJSON_CreateObject());
    return resp;
}

cJSON* MakeToolErrorResultObj(const std::string& error_text) {
    cJSON* result = cJSON_CreateObject();
    cJSON* content = cJSON_CreateArray();
    cJSON* item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "type", "text");
    cJSON_AddStringToObject(item, "text", error_text.c_str());
    cJSON_AddItemToArray(content, item);
    cJSON_AddItemToObject(result, "content", content);
    cJSON_AddBoolToObject(result, "isError", true);
    return result;
}

struct SyncToolCallState {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    bool threw = false;
    std::string payload;
};

} // namespace

size_t McpServer::GetPublicToolCount() const {
    size_t count = 0;
    for (const auto* tool : tools_) {
        if (!tool->user_only()) {
            ++count;
        }
    }
    return count;
}

std::optional<std::string> McpServer::HandleHttpRequest(const std::string& message,
                                                        std::string* negotiated_protocol_version) {
    cJSON* root = cJSON_Parse(message.c_str());
    if (root == nullptr) {
        ESP_LOGW(TAG, "HTTP MCP parse error");
        return PrintAndDeleteJson(MakeJsonRpcErrorObj(nullptr, -32700, "Parse error"));
    }

    auto process_single = [this, negotiated_protocol_version](const cJSON* req) -> cJSON* {
        if (!cJSON_IsObject(req)) {
            return MakeJsonRpcErrorObj(nullptr, -32600, "Invalid Request");
        }

        const cJSON* version = cJSON_GetObjectItem(req, "jsonrpc");
        if (!cJSON_IsString(version) || strcmp(version->valuestring, "2.0") != 0) {
            return MakeJsonRpcErrorObj(cJSON_GetObjectItem(req, "id"), -32600, "Invalid jsonrpc version");
        }

        const cJSON* id = cJSON_GetObjectItem(req, "id");
        const cJSON* method = cJSON_GetObjectItem(req, "method");
        if (!cJSON_IsString(method)) {
            // Client JSON-RPC response (no method) -> treat as accepted notification
            return nullptr;
        }

        std::string method_str(method->valuestring);

        // Notifications (no "id" or method starts with "notifications/") return no JSON-RPC body (HTTP 202)
        if (id == nullptr || method_str.rfind("notifications/", 0) == 0) {
            ESP_LOGI(TAG, "HTTP MCP notification: %s", method_str.c_str());
            return nullptr;
        }

        if (!cJSON_IsNumber(id) && !cJSON_IsString(id)) {
            return MakeJsonRpcErrorObj(nullptr, -32600, "Invalid request id");
        }

        const cJSON* params = cJSON_GetObjectItem(req, "params");
        if (params != nullptr && !cJSON_IsObject(params)) {
            return MakeJsonRpcErrorObj(id, -32602, "Invalid params");
        }

        if (method_str == "initialize") {
            std::string proto_ver = "2025-03-26";
            if (cJSON_IsObject(params)) {
                const cJSON* req_ver = cJSON_GetObjectItem(params, "protocolVersion");
                if (cJSON_IsString(req_ver) && req_ver->valuestring != nullptr) {
                    std::string rv(req_ver->valuestring);
                    if (rv == "2024-11-05" || rv == "2025-03-26" || rv == "2025-06-18") {
                        proto_ver = rv;
                    }
                }
                const cJSON* capabilities = cJSON_GetObjectItem(params, "capabilities");
                if (cJSON_IsObject(capabilities)) {
                    ParseCapabilities(capabilities);
                }
            }
            if (negotiated_protocol_version) {
                *negotiated_protocol_version = proto_ver;
            }

            const auto* app_desc = esp_app_get_description();
            cJSON* result = cJSON_CreateObject();
            cJSON_AddStringToObject(result, "protocolVersion", proto_ver.c_str());

            cJSON* caps = cJSON_CreateObject();
            cJSON* tools_cap = cJSON_CreateObject();
            cJSON_AddBoolToObject(tools_cap, "listChanged", false);
            cJSON_AddItemToObject(caps, "tools", tools_cap);
            cJSON_AddItemToObject(result, "capabilities", caps);

            cJSON* info = cJSON_CreateObject();
            cJSON_AddStringToObject(info, "name", BOARD_NAME);
            cJSON_AddStringToObject(info, "version", app_desc ? app_desc->version : "1.0.0");
            cJSON_AddItemToObject(result, "serverInfo", info);

            ESP_LOGW(TAG, "HTTP MCP initialize -> protocolVersion=%s, tools=%u",
                     proto_ver.c_str(), static_cast<unsigned>(GetPublicToolCount()));
            return MakeJsonRpcResultObj(id, result);
        }

        if (method_str == "ping") {
            return MakeJsonRpcResultObj(id, cJSON_CreateObject());
        }

        if (method_str == "tools/list") {
            bool list_user_only_tools = false;
            if (cJSON_IsObject(params)) {
                const cJSON* with_user = cJSON_GetObjectItem(params, "withUserTools");
                if (cJSON_IsBool(with_user)) {
                    list_user_only_tools = cJSON_IsTrue(with_user);
                }
            }

            cJSON* result = cJSON_CreateObject();
            cJSON* tools_arr = cJSON_CreateArray();
            for (const auto* tool : tools_) {
                if (!list_user_only_tools && tool->user_only()) {
                    continue;
                }
                cJSON* tool_obj = cJSON_Parse(tool->to_json().c_str());
                if (!tool_obj) {
                    continue;
                }
                // Replace dots with underscores for OpenAI / Gemini / Anthropic tool name compatibility
                std::string safe_name = SanitizeMcpToolName(tool->name());
                cJSON_ReplaceItemInObject(tool_obj, "name", cJSON_CreateString(safe_name.c_str()));
                cJSON_AddItemToArray(tools_arr, tool_obj);
            }
            cJSON_AddItemToObject(result, "tools", tools_arr);
            return MakeJsonRpcResultObj(id, result);
        }

        if (method_str == "resources/list") {
            cJSON* result = cJSON_CreateObject();
            cJSON_AddItemToObject(result, "resources", cJSON_CreateArray());
            return MakeJsonRpcResultObj(id, result);
        }

        if (method_str == "prompts/list") {
            cJSON* result = cJSON_CreateObject();
            cJSON_AddItemToObject(result, "prompts", cJSON_CreateArray());
            return MakeJsonRpcResultObj(id, result);
        }

        if (method_str == "tools/call") {
            if (!cJSON_IsObject(params)) {
                return MakeJsonRpcErrorObj(id, -32602, "Missing params");
            }
            const cJSON* name_item = cJSON_GetObjectItem(params, "name");
            if (!cJSON_IsString(name_item) || !name_item->valuestring) {
                return MakeJsonRpcErrorObj(id, -32602, "Missing tool name");
            }
            const cJSON* args_item = cJSON_GetObjectItem(params, "arguments");
            if (args_item != nullptr && !cJSON_IsObject(args_item)) {
                return MakeJsonRpcErrorObj(id, -32602, "Invalid tool arguments");
            }

            std::string req_name(name_item->valuestring);
            auto tool_iter = std::find_if(tools_.begin(), tools_.end(),
                                          [&req_name](const McpTool* t) {
                                              return t->name() == req_name ||
                                                     SanitizeMcpToolName(t->name()) == req_name;
                                          });
            if (tool_iter == tools_.end()) {
                ESP_LOGW(TAG, "HTTP MCP unknown tool: %s", req_name.c_str());
                return MakeJsonRpcErrorObj(id, -32602, "Unknown tool: " + req_name);
            }

            PropertyList arguments = (*tool_iter)->properties();
            try {
                for (auto& argument : arguments) {
                    bool found = false;
                    if (cJSON_IsObject(args_item)) {
                        const cJSON* value = cJSON_GetObjectItem(args_item, argument.name().c_str());
                        if (argument.type() == kPropertyTypeBoolean && cJSON_IsBool(value)) {
                            argument.set_value<bool>(cJSON_IsTrue(value));
                            found = true;
                        } else if (argument.type() == kPropertyTypeInteger && cJSON_IsNumber(value)) {
                            argument.set_value<int>(static_cast<int>(std::lround(value->valuedouble)));
                            found = true;
                        } else if (argument.type() == kPropertyTypeString && cJSON_IsString(value) && value->valuestring) {
                            argument.set_value<std::string>(value->valuestring);
                            found = true;
                        }
                    }
                    if (!argument.has_default_value() && !found) {
                        return MakeJsonRpcErrorObj(id, -32602, "Missing valid argument: " + argument.name());
                    }
                }
            } catch (const std::exception& e) {
                return MakeJsonRpcErrorObj(id, -32602, e.what());
            }

            ESP_LOGW(TAG, "HTTP MCP tools/call: %s", (*tool_iter)->name().c_str());

            auto state = std::make_shared<SyncToolCallState>();
            McpTool* tool_ptr = *tool_iter;
            Application::GetInstance().Schedule([state, tool_ptr, arguments = std::move(arguments)]() {
                std::string result_payload;
                bool threw = false;
                try {
                    result_payload = tool_ptr->Call(arguments);
                } catch (const std::exception& e) {
                    threw = true;
                    result_payload = e.what();
                } catch (...) {
                    threw = true;
                    result_payload = "Unknown tool execution error";
                }
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->payload = std::move(result_payload);
                    state->threw = threw;
                    state->done = true;
                }
                state->cv.notify_one();
            });

            std::unique_lock<std::mutex> lock(state->mutex);
            if (!state->cv.wait_for(lock, std::chrono::seconds(10), [&state]() { return state->done; })) {
                ESP_LOGE(TAG, "HTTP MCP tool timed out: %s", (*tool_iter)->name().c_str());
                return MakeJsonRpcResultObj(id, MakeToolErrorResultObj("Tool execution timed out"));
            }

            if (state->threw) {
                ESP_LOGW(TAG, "HTTP MCP tool error (%s): %s", (*tool_iter)->name().c_str(), state->payload.c_str());
                return MakeJsonRpcResultObj(id, MakeToolErrorResultObj(state->payload));
            }

            cJSON* call_result = cJSON_Parse(state->payload.c_str());
            if (!call_result) {
                return MakeJsonRpcResultObj(id, MakeToolErrorResultObj("Invalid tool result JSON"));
            }
            return MakeJsonRpcResultObj(id, call_result);
        }

        ESP_LOGW(TAG, "HTTP MCP method not found: %s", method_str.c_str());
        return MakeJsonRpcErrorObj(id, -32601, "Method not found: " + method_str);
    };

    if (cJSON_IsArray(root)) {
        int count = cJSON_GetArraySize(root);
        if (count == 0) {
            cJSON_Delete(root);
            return PrintAndDeleteJson(MakeJsonRpcErrorObj(nullptr, -32600, "Empty batch"));
        }
        cJSON* batch_resp = cJSON_CreateArray();
        for (int i = 0; i < count; ++i) {
            cJSON* item_resp = process_single(cJSON_GetArrayItem(root, i));
            if (item_resp != nullptr) {
                cJSON_AddItemToArray(batch_resp, item_resp);
            }
        }
        cJSON_Delete(root);
        if (cJSON_GetArraySize(batch_resp) == 0) {
            cJSON_Delete(batch_resp);
            return std::nullopt;
        }
        return PrintAndDeleteJson(batch_resp);
    }

    cJSON* single_resp = process_single(root);
    cJSON_Delete(root);
    if (single_resp == nullptr) {
        return std::nullopt;
    }
    return PrintAndDeleteJson(single_resp);
}
