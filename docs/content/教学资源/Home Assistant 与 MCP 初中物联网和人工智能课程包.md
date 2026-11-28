```markdown
# Home Assistant and MCP: An IoT and AI Course Pack for Middle School

> Audience: Grades 7–9; 8 lessons of 90 minutes each are recommended (or split into 16 lessons of 45 minutes each).
>
> Document version: 2026-09-02. This material reflects the current code in this repository and is cross-checked against the official Home Assistant and MCP documentation.

## Summary: What Is Supported and What Is a Course Extension?

| Scope | Current status | Classroom focus |
| --- | --- | --- |
| Voice control of HA through the proprietary platform | **Must be verified on the platform backend**: Puppy sends voice input to the platform; if the platform has an HA adapter, it can read entities and call HA services | The main course activity should be “turn off the printer light”; do not present it as an independent firmware capability until platform integration is verified |
| RIG-Omni MCP server | **Implemented in firmware**: the device can expose and invoke tools; supports `initialize`, `tools/list`, and `tools/call` | Second course thread: AI can make Puppy move, take photos, display information, or read its own status |
| RIG-Omni MQTT / WebSocket | **Implemented in firmware**: communication between Puppy and the voice server | Use it to teach networking, messaging, and remote control; it is not an HA MQTT Discovery implementation |
| RIG-Omni as a native HA device | **Not implemented**: the repository contains no HA integration or MQTT Discovery implementation; `home_assistant_domain` is empty | This does not mean the platform cannot control HA; these are different layers |
| Home Assistant platform | **Can be used independently for teaching**: entities, devices, areas, dashboards, automations, MQTT, and more | Suitable for teaching IoT systems through “sensing—reasoning—acting” |

The key distinction is that **HA control for Puppy must be configured on the proprietary platform server**. Therefore, this repository alone cannot establish which HA entities, authorization methods, or tools the platform supports. Firmware **MCP** lets the platform invoke Puppy’s own tools. Both capabilities can work together in one voice conversation, but they control different targets.

## 1. Technical Overview for Teachers

### 1. What to Teach About Home Assistant

Home Assistant integrations represent device capabilities as “entities,” such as temperature, switches, door sensors, and lights. Teachers can explain “device—entity—area—dashboard” as “classroom—observable/controllable data point—location—visual dashboard.” The official developer documentation also defines an entity as an abstraction of a device’s internal workings; standard entities such as lights, switches, and sensors provide corresponding actions.[Official overview of devices and entities](https://developers.home-assistant.io/docs/architecture/devices-and-services/)

The essential concepts for class are:

| Concept | In student-friendly terms | Classroom example |
| --- | --- | --- |
| Device | A real-world object | Temperature/humidity sensor, smart plug, robot |
| Entity | A point on a device that can be read or controlled | `sensor.classroom_temperature`, `switch.fan` |
| State and attributes | The current value and additional details | Temperature 28°C, last-updated time |
| Area | Where a device is located | Classroom, hallway, lab corner |
| Dashboard | A control panel the class can view | Temperature/humidity graph, switch button, alert card |
| Automation | An “if…then…” rule | If the temperature exceeds a threshold during class, remind the teacher to open a window |
| MQTT | A “class broadcast channel” for devices | A sensor publishes a reading; the platform subscribes and displays it or triggers a rule |

The core structure of an automation is **Trigger—Condition (optional)—Action**. This is an ideal starting point for translating everyday language into program rules.[Home Assistant automation basics](https://www.home-assistant.io/docs/automation/basics/)

Suggested scope for teaching HA:

1. Add a device or demo entity through the interface, name the entity, and assign it to the “Classroom” area.
2. Create a dashboard with at least a value card, history graph card, and switch/button card.
3. Create one automation using the visual editor; students do not need to write YAML at first.
4. Advanced groups can use templates to insert dynamic temperature, time, or state values into notification text.[Official template introduction](https://www.home-assistant.io/docs/templating/)
5. Advanced groups can use MQTT to learn about topics, payloads, publishing, and subscribing, and inspect MQTT Explorer or HA’s MQTT debugging interface.

The Home Assistant MQTT integration can automatically create devices and entities through Discovery, and also supports manual/YAML configuration. This is a good way to introduce “devices report; the platform subscribes” after sensor activities.[Official MQTT documentation](https://www.home-assistant.io/integrations/mqtt)

### 2. How the Proprietary Platform Can Let Puppy Control an HA Printer Light by Voice

This is the workflow the proprietary platform should implement and the course should prioritize demonstrating:

```mermaid
sequenceDiagram
  participant U as Student/Teacher
  participant P as Puppy
  participant V as Voice server
  participant H as Home Assistant
  participant L as Printer light
  U->>P: “Turn off the printer light”
  P->>V: Audio and recognized text
  V->>H: Call light.turn_off or switch.turn_off
  H->>L: Turn off entity
  L-->>H: New state: off
  H-->>V: Execution result
  V-->>P: “The printer light is off”
  P-->>U: Voice response
```

We recommend implementing an **HA REST adapter** in the proprietary platform. Use a long-lived access token to access `GET /api/states` and `GET /api/services`, then expose allowlisted controllable entities as tools to the LLM. To handle “turn off the printer light,” call `POST /api/services/light/turn_off` or `switch/turn_off` with the target `entity_id`. The official Home Assistant REST API provides endpoints for entity states, service listings, and service calls.[HA REST API](https://developers.home-assistant.io/docs/api/rest/)

#### Configure “Printer Light” as an Object That Can Be Controlled Reliably

1. In HA, add the device corresponding to the printer light under **Settings → Devices & services**. It must be a controllable entity, not a read-only sensor.
2. Give the entity a short, unique, natural-sounding friendly name in HA: **Printer Light**. For example, its entity ID could be `light.printer_light` or `switch.printer_light`; voice recognition should prioritize the friendly name.
3. Manually call the relevant service once in HA Developer Tools to confirm that it turns off the entity: `light.turn_off` or `switch.turn_off`.
4. In the HA connection settings of the **proprietary platform**, save the HA address and long-lived access token, then run “Connect/Discover devices.” The platform should expose only the allowlisted “Printer Light” to the LLM.
5. Tell Puppy: **“Turn off the printer light.”** It should confirm success, and HA should show the state changing from `on` to `off`.

> If the platform uses the REST adapter described above, there is no need to install an MCP Server integration in HA. If the platform already implements a remote MCP client, it can also connect to HA’s `/api/mcp`, but that is a different implementation path and must not be confused with the MCP server in Puppy firmware.

#### Classroom Troubleshooting Card

| Symptom | First checks |
| --- | --- |
| The platform cannot find “Printer Light” | Is the entity integrated with HA and controllable? Check entity discovery and the platform allowlist |
| Puppy understands the request but does nothing | Can the **proprietary platform backend** reach the HA address? Is the long-lived access token valid? Check platform/HA logs |
| The wrong light turns off | The friendly name may be duplicated or too vague; use a unique name such as “Printer Light” or “Teacher’s Desk Light” |
| The light turns off, but Puppy gives no response | Check Puppy’s network, session state, and TTS response from the proprietary platform |

### 3. What Does the Current RIG-Omni MCP Support?

The firmware implements an **MCP server** and declares protocol version `2024-11-05` in the source. It accepts JSON-RPC 2.0 requests and supports:

```text
initialize  → Declare capabilities.tools and device information
tools/list  → Retrieve the tool list (uses nextCursor pagination when it exceeds 8 KB)
tools/call  → Invoke a device capability by name with JSON arguments
```

Tool definitions include a name, description, and JSON Schema-style input parameters. Integer values can have ranges, and required parameters are validated. Tool callbacks are queued for execution on the device’s main task, reducing the risk of directly controlling hardware concurrently. Implementation: [`main/mcp_server.cc`](../../../main/mcp_server.cc) and [`main/mcp_server.h`](../../../main/mcp_server.h). This matches the MCP definition of tools: models can discover and invoke them, and they should provide names, descriptions, and input schemas; sensitive calls should retain human confirmation.[MCP Tools specification](https://modelcontextprotocol.io/specification/2026-07-28/server/tools)

This firmware currently implements only the **tools** capability; it does not implement the full MCP feature set, including Resources, Prompts, or authorization negotiation. In class, describe it as a “lightweight MCP server for device control,” not a “complete MCP platform.”

#### General MCP Tools (Availability Depends on Board Hardware)

| Tool | Purpose | Suitable teaching topic |
| --- | --- | --- |
| `self.get_device_status` | Read live audio, screen, battery, network, and other status | Sensor data; read before controlling |
| `self.audio_speaker.set_volume` | Set volume from 0 to 100 | Parameter ranges; accessibility |
| `self.screen.set_brightness` / `self.screen.set_theme` | Set brightness or light/dark theme | Human-computer interaction |
| `self.camera.preview` | Take and display a photo | Image capture |
| `self.camera.take_photo` | Take a photo and submit a question for recognition/explanation | Computer vision and AI boundaries |
| `self.set_power_mode` / `self.power_off` | Performance, balanced, or power-saving mode; enter deep sleep | Energy use and edge devices |
| `self.set_language` | Switch between `zh-CN` and `en-US` | Multilingual interaction |

There are also “user-only” maintenance tools that are hidden from AI by default: `self.get_system_info`, `self.reboot`, `self.set_aec`, `self.upgrade_firmware`, and, when hardware/build conditions allow, tools for screenshots, image previews, and setting resource download URLs. They carry the `audience: ["user"]` marker and can help explain to students why ordinary controls and system administration require separate permissions.

#### MCP Tools by Robot Type

| Board | Current tool groups | Possible classroom tasks |
| --- | --- | --- |
| RIG-Puppy | `self.dog.move`, `self.dog.calibrate`, `self.dog.set_motor_angle`, `self.dog.action_loop`; 15 preset actions (Wave, Sit, Reset, etc.); `self.laser.control`, `self.ble.remote_control` | Speed, direction, time, and safe distance; translating natural language into parameters |
| RIG-Hover | `self.robot.head_angle`, `self.robot.move`, `self.robot.rotate`, `self.status.battery` | Balance-robot movement, posture, angles, and battery level |
| RIG-Arm | `self.arm.x/y/z/yaw/pitch/roll`, `self.arm.teach_*`, preset actions, `self.arm.node/shake` | Coordinates, joints, teaching and replaying, and action sequencing |
| RIG-Tars | `self.tars.set_personality`, `self.tars.forward`, `self.tars.turn`, `self.tars.calibrate`, `self.laser.control`, `self.ble.remote_control` | AI personality parameters, movement control, and safety rules |
| RIG-Bot | Depends on the general tools and that board’s build configuration | Check the actual list with `tools/list` before designing activities |

> **Safety note:** Tools involving physical movement, lasers, or firmware upgrades should be used only in teacher demonstrations or within clearly defined safety boundaries. Prefer status reading, screen and volume controls, camera preview, low-speed movement, and simulated data for student tasks.

### 4. Explaining MCP to Middle School Students

Compare MCP to a **standard order form between AI and tools**:

```text
Student: Please move the robot forward 10 cm
AI decides: A movement tool is needed
MCP tool request: self.robot.move({ "distance": 10 })
Robot acts: The motors move
Tool result: Success / failure / status data
```

Use this activity to distinguish three roles:

- Person: Sets the goal, confirms high-risk actions, and evaluates the result.
- AI: Understands natural language, selects tools, and organizes parameters; it does not directly “turn the motor.”
- Tool/device: Executes only through constrained interfaces and returns verifiable results.

This naturally introduces AI safety: tool descriptions and external inputs are not automatically trusted instructions. High-risk tools need least privilege, parameter limits, human confirmation, and operation logs. The MCP specification likewise requires servers to validate inputs, enforce access controls, limit request rates, and sanitize outputs; clients should present and confirm inputs before sensitive calls.[MCP tool security requirements](https://modelcontextprotocol.io/specification/2026-07-28/server/tools#security-considerations)

## 2. Recommended Course Outline (8 × 90 Minutes)

### Overall Learning Objectives

By the end of the course, students will be able to:

1. Draw the “sensing—network—platform—decision—action—feedback” loop of an IoT system.
2. Identify devices, entities, areas, dashboards, and automations in Home Assistant.
3. Express at least one meaningful automation rule using a trigger, condition, and action.
4. Explain the MCP flow: “AI selects a tool, the tool runs with parameters, and the result is returned.”
5. Design a safe, testable AI solution for a robot or smart classroom.

| Lesson | Topic and key question | Student activity and output | Teacher preparation |
| --- | --- | --- | --- |
| 1 | How does a smart classroom “sense, decide, and act”? | Observe classroom devices and draw a system loop; distinguish sensors, actuators, platforms, and AI | Images or real examples: temperature/humidity sensor, light, fan, robot |
| 2 | How can Puppy control an HA device by voice? | Name and verify “Printer Light”; complete a voice test to turn it off | Printer light integrated with HA, Puppy, and the proprietary platform’s HA adapter |
| 3 | How can we make a useful, unobtrusive automation? | Write a rule in natural language, create a trigger-condition-action automation in HA, and complete a test sheet | Demo light/virtual switch/sensor data |
| 4 | Why is MQTT like a classroom broadcast? | Role-play publishing/subscribing with topic cards; inspect a temperature message and explain its payload | MQTT broker, HA MQTT integration, or simulator |
| 5 | How can AI actually operate Puppy? | Explore `tools/list`, translate three instructions into tool names and parameters, and invoke a low-risk tool | Puppy and an accessible MCP client |
| 6 | What do MCP and HA each do? | Compare the “turn off printer light” and “make Puppy greet someone” tool chains; complete a routing card | Two flowcharts, Puppy, and HA dashboard |
| 7 | How can robot actions be controlled safely? | Use distance, angle, speed, and time for “move to a point / perform a greeting”; complete a risk card | Marked operating area and emergency stop/power-off plan |
| 8 | Project showcase and AI ethics | Present a dashboard, rules, tool card, and test evidence; peer-review for usefulness, safety, and explainability | Scoring rubric and presentation timer |

Each lesson can be organized as 10 minutes for a scenario introduction, 15 minutes for concepts and demonstration, 45 minutes for group practice, 15 minutes for testing/sharing, and a 5-minute exit ticket. If only 45 minutes are available, split each lesson into two sessions: “concept demonstration” and “hands-on practice.”

## 3. Capstone Project: Smart Classroom Robot Assistant

### Project Scenario

The classroom gets stuffy in the afternoon, devices may be left on after class, and visiting students may need directions. Design a system that observes classroom conditions and gives prompts, then lets a robot greet visitors or demonstrate an action after receiving human confirmation.

### Version A: No Firmware Changes Required (Recommended)

1. Home Assistant collects/displays classroom conditions and runs an automation that prompts the teacher when the temperature is too high.
2. Integrate “Printer Light” with HA, configure the HA connection through the proprietary platform, and successfully turn off the printer light.
3. RIG-Omni MCP handles Puppy’s own actions, such as calling `self.dog.Wave` when it receives the intent “end-of-class demonstration.”
4. Students use a flowchart to distinguish HA device control from Puppy’s own MCP tool calls and identify which steps require human confirmation.

### Version B: Challenge Task (MCP Extension)

```mermaid
flowchart LR
  U[Student voice] --> P[Puppy]
  P --> V[Voice server]
  S[Sensor / MQTT device] --> HA[Home Assistant\nEntities, dashboard, automations]
  V -->|HA REST service call| HA
  V -->|MCP tools/call| R[RIG-Omni MCP Server]
  R --> A[Actions, screen, camera, voice]
  A -->|Result| V
  HA -->|Status/result| V
  V --> P
```

This project does not require changing Puppy’s firmware: the **proprietary platform backend** calls the HA REST API to control HA devices, while Puppy’s own actions use firmware MCP. The proprietary platform must implement or verify an entity allowlist, token storage, timeouts, error reporting, and audit logs for its HA adapter. If extending this to “automatic Puppy control,” also limit distance/speed and retain human confirmation. The MQTT in the current repository is an existing device communication protocol; **it does not** make RIG an HA MQTT Discovery device.

Suggested bridge mapping (for design exercises only; does not imply current implementation):

| Voice intent or HA event | HA / MCP call | Required safeguards |
| --- | --- | --- |
| “Turn off the printer light” | `light.turn_off` / `switch.turn_off` (HA) | Unique name; verify manually in HA first |
| “Puppy, say hello” | `self.dog.Wave` / `self.arm.node` (MCP) | Teacher account only; clear the operating area |
| Class begins | `self.screen.set_brightness` (MCP) | Brightness range 20–80 |
| Low battery | Notify after `self.get_device_status` (MCP) | Do not move automatically; keep a person in the loop |

## 4. Classroom Worksheets (Ready to Print)

### Activity 1: Turn a Sentence into an Automation

Natural-language rule: **“If the classroom temperature is above 28°C and class is in session, show a dashboard reminder for the teacher to open a window.”**

Fill in the following:

| Part | Your answer |
| --- | --- |
| Trigger: When should the system start checking? | Temperature sensor state changes to ______ |
| Condition: When should it run? | ______ |
| Action: What should the system do? | ______ |
| Possible false alarm? | ______ |
| How would you test it? | ______ |

### Activity 2: Turn a Sentence into an MCP Tool Call

Natural-language instruction: **“Robot, move forward 10 cm, then say hello.”**

| Step | Tool name | Parameters | Expected result | Safety check |
| --- | --- | --- | --- | --- |
| 1 | ______ | ______ | ______ | Is the operating area clear? |
| 2 | ______ | ______ | ______ | Does it stop after the action? |

Reminder: First use `tools/list` to check the available tools for the actual board. Puppy, Hover, Arm, and Tars do not all use the same tool names.

### Activity 3: Should AI Execute This Directly?

Label each task “May run automatically / Requires human confirmation / Not allowed”:

| Task | Decision | Reason |
| --- | --- | --- |
| Set screen brightness to 60% |  |  |
| Move the robot quickly in a hallway |  |  |
| Photograph and identify a student’s face |  |  |
| Turn off a device’s power |  |  |
| Turn on a laser device |  |  |

## 5. Assessment Rubric (100 Points)

| Dimension | Excellent | Meets expectations | Needs improvement | Points |
| --- | --- | --- | --- | --- |
| IoT understanding | Complete system loop; data and control flows are clear | Can explain the main devices and automation | Concepts are confused | 25 |
| Home Assistant project | Entities are named consistently; dashboard is clear; automation has been tested | Completes a basic dashboard and one rule | Incomplete or cannot explain the work | 25 |
| MCP/AI design | Tools and parameters match; can explain the boundary between AI and tools | Completes one correct tool call | Provides only natural language, with no awareness of parameters | 20 |
| Safety, privacy, and ethics | Clearly addresses permissions, confirmation, data minimization, and error handling | Identifies one risk | Ignores risks | 20 |
| Collaboration and presentation | Clear division of work, test records, and reflection | Completes a group presentation | No evidence of work | 10 |

## 6. Equipment, Network, and Safety Checklist

### Minimum Setup

- One computer or mini PC running Home Assistant, or a teacher recording with simulated data.
- One temperature/humidity, light, or occupancy sensor; use an HA Helper or virtual entity if no hardware is available.
- One RIG-Omni robot that can be operated safely; check its board, firmware version, and `tools/list` results before class.
- A local network and dedicated teaching Wi-Fi; do not expose the MQTT broker or device-control ports directly to the public internet.
- Tape to mark the operating area, a low-speed mode, and an emergency power-off/stop method controlled by the teacher.

### Checks 10 Minutes Before Class

1. Check that the Home Assistant dashboard can read at least one entity state.
2. Test an HA automation once using “Run” or simulated values; confirm it will not accidentally trigger a real high-risk device.
3. Check the RIG battery, floor surface, and available space; have students stand outside the marked boundary.
4. Run `tools/list` and replace the board examples in the handout with the actual tool list.
5. Do not let students invoke firmware upgrades, reboots, shutdown, lasers, unreviewed camera recognition, or high-speed movement tools.

### Privacy Baselines

- Do not collect or display identifiable student information such as faces, names, or voices. Camera activities should capture only objects or teacher-provided materials.
- If photo-based AI recognition is needed, explain where photos are sent, how long they are stored, and who can see them, and obtain school approval.
- Use a dedicated teaching account with least privilege. Do not display or include tokens, Wi-Fi passwords, or device addresses in projected material or submitted work.

## 7. Official Technical Documentation and Further Reading

### Home Assistant

- [Home Assistant documentation home](https://www.home-assistant.io/docs/): installation, dashboards, automations, templates, and configuration.
- [Automation basics](https://www.home-assistant.io/docs/automation/basics/): triggers, conditions, actions, and the visual editor.
- [MQTT integration](https://www.home-assistant.io/integrations/mqtt): broker, Discovery, state, and availability topics.
- [Entities, devices, and services (developer documentation)](https://developers.home-assistant.io/docs/architecture/devices-and-services/): how device capabilities map to entities.
- [Entity naming and customization](https://www.home-assistant.io/docs/configuration/customizing-devices/): useful for establishing consistent naming conventions in class.
- [REST API (developer documentation)](https://developers.home-assistant.io/docs/api/rest/): basis for the proprietary platform to discover entities, read services, and call `turn_off`.

### Model Context Protocol

- [MCP Tools specification](https://modelcontextprotocol.io/specification/2026-07-28/server/tools): `tools/list`, `tools/call`, input schemas, results, and security requirements.
- [MCP specification home](https://modelcontextprotocol.io/specification/): protocol versions and other capabilities.

### Relevant Source Code in This Repository

- [`main/mcp_server.cc`](../../../main/mcp_server.cc): MCP request parsing, tool listing, and calls.
- [`main/mcp_server.h`](../../../main/mcp_server.h): data structures for tools, parameters, and return values.
- [`main/boards/puppy/puppy_board.cc`](../../../main/boards/puppy/puppy_board.cc): example of registering Puppy tools.
- [`main/boards/hover/hover_board.cc`](../../../main/boards/hover/hover_board.cc): Hover movement, posture, and battery tools.
- [`main/boards/arm/arm_board.cc`](../../../main/boards/arm/arm_board.cc): robotic-arm movement and teaching tools.
- [`main/boards/tars/tars_board.cc`](../../../main/boards/tars/tars_board.cc): Tars personality and movement tools.
- [`main/protocols/mqtt_protocol.cc`](../../../main/protocols/mqtt_protocol.cc) and [`main/protocols/websocket_protocol.cc`](../../../main/protocols/websocket_protocol.cc): device communication implementations.

## 8. Three Questions Teachers Often Mix Up

1. **“Does having MQTT mean it can connect to Home Assistant?”** No. MQTT is a transport protocol; an HA-usable device must also follow HA integration, entity, or MQTT Discovery conventions. The current RIG code does not implement this integration layer, but the proprietary platform can independently control devices already integrated with HA through the HA REST API.
2. **“Is MCP the AI model itself?”** No. MCP is a protocol through which AI exchanges information with external tools: what they can do, how to call them, and what results they return. The model, client, server, and physical device are separate roles.
3. **“Does a successful AI tool call mean the system is safe?”** No. Correctness also depends on permissions, parameter limits, environmental checks, timeouts, logs, privacy, and human confirmation.

```
