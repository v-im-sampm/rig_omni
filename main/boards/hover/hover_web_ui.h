#ifndef HOVER_WEB_UI_H
#define HOVER_WEB_UI_H

static const char HOVER_WEB_UI_HTML[] = R"rawliteral(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<title>RIG Hover Control &amp; Tuning</title>
<style>
:root{
  --bg:#0d1117;--card:#161b22;--card2:#1c2330;--border:#2d3646;
  --text:#e6edf3;--muted:#8b949e;--accent:#00d4ff;--accent2:#58a6ff;
  --ok:#3fb950;--warn:#d29922;--danger:#f85149;--purple:#bc8cff;
}
*{box-sizing:border-box;margin:0;padding:0;}
body{font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;background:var(--bg);color:var(--text);line-height:1.4;padding-bottom:40px;}
header{position:sticky;top:0;z-index:50;background:rgba(13,17,23,.95);backdrop-filter:blur(8px);border-bottom:1px solid var(--border);padding:10px 14px;display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:8px;}
.brand{display:flex;align-items:center;gap:10px;}
.brand h1{font-size:17px;color:var(--accent);letter-spacing:.3px;}
.badges{display:flex;flex-wrap:wrap;gap:6px;align-items:center;}
.badge{font-size:11px;font-weight:600;padding:3px 8px;border-radius:99px;background:var(--card2);border:1px solid var(--border);color:var(--muted);}
.badge.ok{color:var(--ok);border-color:rgba(63,185,80,.4);background:rgba(63,185,80,.1);}
.badge.warn{color:var(--warn);border-color:rgba(210,153,34,.4);background:rgba(210,153,34,.1);}
.badge.danger{color:var(--danger);border-color:rgba(248,81,73,.5);background:rgba(248,81,73,.15);}
.estop-btn{background:var(--danger);color:#fff;border:none;border-radius:8px;padding:7px 14px;font-weight:700;font-size:12px;cursor:pointer;letter-spacing:.5px;}
.estop-btn.active{background:#ff1e1e;box-shadow:0 0 14px rgba(248,81,73,.8);animation:pulse 1s infinite;}
@keyframes pulse{0%,100%{opacity:1;}50%{opacity:.65;}}
nav{display:flex;overflow-x:auto;gap:4px;padding:8px 14px;background:var(--card);border-bottom:1px solid var(--border);}
nav button{background:transparent;border:1px solid transparent;color:var(--muted);padding:7px 14px;border-radius:8px;font-size:13px;font-weight:600;cursor:pointer;white-space:nowrap;}
nav button.active{background:rgba(0,212,255,.12);color:var(--accent);border-color:rgba(0,212,255,.35);}
main{max-width:1160px;margin:0 auto;padding:14px;}
.tab{display:none;}.tab.active{display:block;}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(310px,1fr));gap:14px;}
.card{background:var(--card);border:1px solid var(--border);border-radius:12px;padding:14px;}
.card h2{font-size:14px;color:var(--accent);margin-bottom:10px;display:flex;justify-content:space-between;align-items:center;}
.card h3{font-size:12px;color:var(--muted);text-transform:uppercase;letter-spacing:.5px;margin:10px 0 6px;}
.metrics{display:grid;grid-template-columns:repeat(auto-fit,minmax(88px,1fr));gap:8px;}
.metric{background:var(--card2);border:1px solid var(--border);border-radius:8px;padding:8px;text-align:center;}
.metric .lbl{font-size:10px;color:var(--muted);text-transform:uppercase;}
.metric .val{font-size:18px;font-weight:700;color:var(--text);font-variant-numeric:tabular-nums;}
.metric .sub{font-size:10px;color:var(--accent);}
.btn-row{display:flex;flex-wrap:wrap;gap:6px;margin-top:8px;}
.btn{background:var(--card2);color:var(--text);border:1px solid var(--border);border-radius:8px;padding:7px 12px;font-size:12px;font-weight:600;cursor:pointer;}
.btn:hover{border-color:var(--accent);color:var(--accent);}
.btn.primary{background:var(--accent);color:#061018;border-color:var(--accent);}
.btn.primary:hover{background:#2ce0ff;color:#061018;}
.btn.ok{background:rgba(63,185,80,.15);color:var(--ok);border-color:rgba(63,185,80,.4);}
.btn.warn{background:rgba(210,153,34,.15);color:var(--warn);border-color:rgba(210,153,34,.4);}
.btn.danger{background:rgba(248,81,73,.15);color:var(--danger);border-color:rgba(248,81,73,.4);}
.param-list{display:flex;flex-direction:column;gap:8px;}
.param{display:grid;grid-template-columns:135px 1fr 78px;align-items:center;gap:8px;font-size:12px;}
.param label{color:var(--muted);}
.param input[type=range]{width:100%;accent-color:var(--accent);}
.param input[type=number],.field input[type=text],.field input[type=number],.field select{background:var(--card2);border:1px solid var(--border);border-radius:6px;color:var(--text);padding:5px 7px;font-size:12px;width:100%;}
.field{display:grid;grid-template-columns:145px 1fr;align-items:center;gap:8px;margin-bottom:8px;font-size:12px;}
.field label{color:var(--muted);}
.toggle-row{display:flex;justify-content:space-between;align-items:center;padding:6px 0;font-size:12px;border-bottom:1px solid rgba(45,54,70,.5);}
.toggle-row:last-child{border-bottom:none;}
.joy-wrap{display:flex;flex-direction:column;align-items:center;gap:8px;}
#joyCanvas{background:radial-gradient(circle,#1c2738 0%,#0f1622 72%);border:2px solid var(--border);border-radius:50%;touch-action:none;cursor:crosshair;}
#headGauge{width:100%;max-width:280px;height:140px;display:block;margin:0 auto;}
#scopeCanvas{width:100%;height:210px;background:#0a0e14;border:1px solid var(--border);border-radius:8px;display:block;}
.legend{display:flex;flex-wrap:wrap;gap:10px;font-size:11px;margin-top:6px;color:var(--muted);}
.legend label{display:flex;align-items:center;gap:4px;cursor:pointer;}
.dot{width:9px;height:9px;border-radius:50%;display:inline-block;}
.bar-wrap{height:10px;background:#0a0e14;border:1px solid var(--border);border-radius:5px;overflow:hidden;position:relative;}
.bar-fill{height:100%;background:var(--accent);position:absolute;top:0;}
.note{font-size:11px;color:var(--muted);background:rgba(88,166,255,.08);border:1px solid rgba(88,166,255,.25);border-radius:8px;padding:8px 10px;margin-top:8px;}
.toast{position:fixed;bottom:14px;right:14px;background:var(--card2);border:1px solid var(--accent);color:var(--text);padding:9px 14px;border-radius:8px;font-size:12px;opacity:0;pointer-events:none;transition:opacity .2s;z-index:100;}
.toast.show{opacity:1;}
.kv{display:flex;justify-content:space-between;font-size:12px;padding:4px 0;border-bottom:1px solid rgba(45,54,70,.4);}
.kv span:first-child{color:var(--muted);}
.mono{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;}
</style>
</head>
<body>
<header>
  <div class="brand">
    <h1>RIG Hover Studio</h1>
    <span class="badge" id="bState">INIT</span>
  </div>
  <div class="badges">
    <span class="badge" id="bBatt">--V</span>
    <span class="badge" id="bWifi">WiFi</span>
    <span class="badge" id="bHa">HA: --</span>
    <span class="badge" id="bRc">RC: --</span>
    <button class="estop-btn" id="estopBtn" onclick="toggleEstop()">E-STOP</button>
  </div>
</header>

<nav>
  <button class="active" onclick="openTab('ctrl',this)">Control &amp; Telemetry</button>
  <button onclick="openTab('bal',this)">Balance &amp; Gimbal</button>
  <button onclick="openTab('head',this)">Head Movement</button>
  <button onclick="openTab('ha',this)">Home Assistant (Wyoming)</button>
  <button onclick="openTab('rc',this)">ESP-NOW Remote</button>
</nav>

<main>
<!-- ==================== TAB 1: CONTROL & TELEMETRY ==================== -->
<section id="tab-ctrl" class="tab active">
  <div class="grid">
    <div class="card">
      <h2>Drive Control <span class="badge mono" id="drvReadout">vx:0 vyaw:0</span></h2>
      <div class="joy-wrap">
        <canvas id="joyCanvas" width="210" height="210"></canvas>
        <div style="font-size:11px;color:var(--muted);">Drag pad or hold <b>W/A/S/D</b> (Arrows) to drive · <b>Q/E</b> head · <b>Space</b> stop</div>
      </div>
      <div class="btn-row" style="justify-content:center;">
        <button class="btn" id="btnModeCar" onclick="sendCtrl({mode:0})">Balance Car</button>
        <button class="btn" id="btnModeGimbal" onclick="sendCtrl({mode:1})">Gimbal Mode</button>
        <button class="btn warn" onclick="sendCtrl({capture_zero:true})">Capture Pitch Zero</button>
      </div>
      <h3>Discrete Steps</h3>
      <div class="btn-row">
        <button class="btn" onclick="sendCtrl({move_cm:10})">+10 cm</button>
        <button class="btn" onclick="sendCtrl({move_cm:-10})">-10 cm</button>
        <button class="btn" onclick="sendCtrl({rotate_deg:30})">Turn +30&deg;</button>
        <button class="btn" onclick="sendCtrl({rotate_deg:-30})">Turn -30&deg;</button>
        <button class="btn" onclick="sendCtrl({rotate_deg:360})">Spin 360&deg;</button>
      </div>
    </div>

    <div class="card">
      <h2>Head &amp; Gimbal Quick Control</h2>
      <div class="param-list">
        <div class="param">
          <label>Head Angle (&deg;)</label>
          <input type="range" id="qHeadSlider" min="-75" max="75" step="1" value="0" oninput="setHeadLive(this.value)" onchange="setHeadLive(this.value);this.blur()" onpointerup="this.blur()">
          <input type="number" id="qHeadNum" value="0" step="1" onchange="setHeadLive(this.value);this.blur()">
        </div>
        <div class="btn-row">
          <button class="btn" onclick="setHeadLive(-75)">-75&deg;</button>
          <button class="btn" onclick="setHeadLive(-45)">-45&deg;</button>
          <button class="btn primary" onclick="setHeadLive(0)">0&deg; Center</button>
          <button class="btn" onclick="setHeadLive(45)">+45&deg;</button>
          <button class="btn" onclick="setHeadLive(75)">+75&deg;</button>
          <button class="btn warn" id="btnSweepQuick" onclick="toggleSweep()">Sweep Test</button>
        </div>
        <div class="param" style="margin-top:8px;">
          <label>Gimbal Pitch (&deg;)</label>
          <input type="range" id="qGimbalSlider" min="-45" max="45" step="1" value="0" oninput="setGimbalLive(this.value)" onchange="setGimbalLive(this.value);this.blur()" onpointerup="this.blur()">
          <input type="number" id="qGimbalNum" value="0" step="1" onchange="setGimbalLive(this.value);this.blur()">
        </div>
      </div>

      <h3>Audio &amp; Emotions</h3>
      <div class="param">
        <label>Speaker Volume</label>
        <input type="range" id="volSlider" min="0" max="100" step="5" value="70" onchange="sendCtrl({volume:parseInt(this.value)})">
        <span class="mono" id="volVal">70%</span>
      </div>
      <div class="btn-row">
        <button class="btn primary" onclick="sendCtrl({wyoming_listen:true})">Talk to HA</button>
        <button class="btn" onclick="sendCtrl({sound:'startup'})">Startup SFX</button>
        <button class="btn" onclick="sendCtrl({sound:'hi'})">Hi Chime</button>
        <button class="btn" onclick="sendCtrl({emotion:'neutral'})">Neutral</button>
        <button class="btn" onclick="sendCtrl({emotion:'happy'})">Happy</button>
        <button class="btn" onclick="sendCtrl({emotion:'cool'})">Cool</button>
        <button class="btn" onclick="sendCtrl({emotion:'winking'})">Wink</button>
        <button class="btn" onclick="sendCtrl({emotion:'angry'})">Angry</button>
      </div>
    </div>
  </div>

  <div class="card" style="margin-top:14px;">
    <h2>Live Telemetry
      <span style="display:flex;gap:6px;align-items:center;">
        <select id="pollRate" style="background:var(--card2);color:var(--text);border:1px solid var(--border);border-radius:6px;padding:3px 6px;font-size:11px;" onchange="setPollRate(this.value)">
          <option value="100" selected>10 Hz</option>
          <option value="200">5 Hz</option>
          <option value="500">2 Hz</option>
          <option value="0">Paused</option>
        </select>
        <button class="btn" style="padding:3px 8px;" onclick="clearScope()">Clear</button>
      </span>
    </h2>
    <div class="metrics" style="margin-bottom:10px;">
      <div class="metric"><div class="lbl">Pitch</div><div class="val" id="mPitch">--</div><div class="sub" id="mPitchRef">ref --</div></div>
      <div class="metric"><div class="lbl">Roll</div><div class="val" id="mRoll">--</div><div class="sub" id="mImuInit">IMU --</div></div>
      <div class="metric"><div class="lbl">Yaw</div><div class="val" id="mYaw">--</div><div class="sub" id="mDq">dq --</div></div>
      <div class="metric"><div class="lbl">Head</div><div class="val" id="mHead">--</div><div class="sub" id="mHeadTgt">tgt --</div></div>
      <div class="metric"><div class="lbl">Wheel Vel</div><div class="val" id="mVel">--</div><div class="sub" id="mWheelX">x --m</div></div>
      <div class="metric"><div class="lbl">Torque L/R</div><div class="val" id="mTor">--</div><div class="sub" id="mBalU">u --</div></div>
    </div>
    <canvas id="scopeCanvas" width="900" height="210"></canvas>
    <div class="legend">
      <label><input type="checkbox" id="trPitch" checked><span class="dot" style="background:#00d4ff"></span>Pitch (&deg;)</label>
      <label><input type="checkbox" id="trRef" checked><span class="dot" style="background:#d29922"></span>Pitch Ref (&deg;)</label>
      <label><input type="checkbox" id="trDq"><span class="dot" style="background:#bc8cff"></span>Pitch Rate dq/5</label>
      <label><input type="checkbox" id="trU" checked><span class="dot" style="background:#f85149"></span>Torque u/10</label>
      <label><input type="checkbox" id="trVel"><span class="dot" style="background:#3fb950"></span>Wheel Vel/2</label>
      <label><input type="checkbox" id="trHead" checked><span class="dot" style="background:#ff9f43"></span>Head Angle (&deg;)</label>
    </div>
  </div>
</section>

<!-- ==================== TAB 2: BALANCE & GIMBAL TUNING ==================== -->
<section id="tab-bal" class="tab">
  <div class="btn-row" style="margin:0 0 12px;">
    <button class="btn primary" onclick="saveNvs()">Save All to Flash (NVS)</button>
    <button class="btn" onclick="loadConfig()">Reload Current</button>
    <button class="btn danger" onclick="resetDefaults()">Reset Factory Defaults</button>
    <button class="btn" onclick="exportJson()">Export JSON</button>
    <button class="btn" onclick="document.getElementById('importFile').click()">Import JSON</button>
    <input type="file" id="importFile" accept=".json" style="display:none" onchange="importJson(this)">
  </div>

  <div class="grid">
    <div class="card">
      <h2>Balance Controller (LQR / PID)</h2>
      <div class="field">
        <label>Algorithm</label>
        <select id="cfg_balance_algo" onchange="patchCfg('balance',{algo:parseInt(this.value)})">
          <option value="0">Discrete LQR (Default)</option>
          <option value="1">Cascaded PID</option>
        </select>
      </div>
      <h3>LQR State Feedback Gains (u = -K&middot;x)</h3>
      <div class="param-list" id="pLqr"></div>
      <h3>Cascaded PID Gains (when PID selected)</h3>
      <div class="param-list" id="pPid"></div>
    </div>

    <div class="card">
      <h2>Balance Calibration &amp; Friction</h2>
      <div class="btn-row" style="margin:0 0 8px;">
        <button class="btn warn" onclick="sendCtrl({capture_zero:true});setTimeout(loadConfig,250)">Capture Upright Pitch Zero</button>
      </div>
      <div class="param-list" id="pBalCore"></div>
      <div class="toggle-row">
        <span>Position Hold When Stopped</span>
        <input type="checkbox" id="cfg_pos_hold" onchange="patchCfg('balance',{pos_hold_enable:this.checked?1:0})">
      </div>
      <h3>Drive &amp; Yaw Loop</h3>
      <div class="param-list" id="pDrive"></div>
    </div>

    <div class="card">
      <h2>Fall / Stand Safety &amp; Gimbal Mode</h2>
      <h3>Fall &amp; Recovery Thresholds</h3>
      <div class="param-list" id="pSafety"></div>
      <h3>Gimbal Pedestal Mode (PD + Gravity FF)</h3>
      <div class="param-list" id="pGimbal"></div>
    </div>
  </div>
</section>

<!-- ==================== TAB 3: HEAD MOVEMENT TUNING ==================== -->
<section id="tab-head" class="tab">
  <div class="grid">
    <div class="card">
      <h2>Live Head Position &amp; Test</h2>
      <canvas id="headGauge" width="280" height="140"></canvas>
      <div class="param-list" style="margin-top:8px;">
        <div class="param">
          <label>Target Angle (&deg;)</label>
          <input type="range" id="hTgtSlider" min="-90" max="90" step="1" value="0" oninput="setHeadLive(this.value)" onchange="setHeadLive(this.value);this.blur()" onpointerup="this.blur()">
          <input type="number" id="hTgtNum" value="0" step="1" onchange="setHeadLive(this.value);this.blur()">
        </div>
      </div>
      <div class="btn-row" style="justify-content:center;">
        <button class="btn" onclick="setHeadLive(-75)">-75&deg;</button>
        <button class="btn" onclick="setHeadLive(-30)">-30&deg;</button>
        <button class="btn primary" onclick="setHeadLive(0)">0&deg; Center</button>
        <button class="btn" onclick="setHeadLive(30)">+30&deg;</button>
        <button class="btn" onclick="setHeadLive(75)">+75&deg;</button>
      </div>
      <div class="btn-row" style="justify-content:center;">
        <button class="btn warn" id="btnSweepHead" onclick="toggleSweep()">Toggle Sinusoidal Sweep Test</button>
        <button class="btn primary" onclick="saveNvs()">Save Tuning to Flash</button>
      </div>
      <div class="note">
        Run the <b>Sweep Test</b> while balancing to tune <b>Smoothing</b>, <b>Max Slew Rate</b>, and <b>CG Pitch Compensation (cos/sin)</b> until head rotation causes zero pitch drift.
      </div>
    </div>

    <div class="card">
      <h2>Head Servo &amp; Dynamics Tuning</h2>
      <div class="param-list" id="pHead"></div>
      <div class="toggle-row">
        <span>Invert Head Servo Direction</span>
        <input type="checkbox" id="cfg_head_invert" onchange="patchCfg('head',{invert:this.checked?1:0})">
      </div>
      <div class="toggle-row">
        <span>Head Servo Torque Enable (EM3 ID=3)</span>
        <input type="checkbox" id="cfg_head_torque" onchange="patchCfg('head',{torque_enable:this.checked?1:0})">
      </div>
    </div>
  </div>
</section>

<!-- ==================== TAB 4: HOME ASSISTANT (WYOMING) ==================== -->
<section id="tab-ha" class="tab">
  <div class="grid">
    <div class="card">
      <h2>Wyoming Satellite Status</h2>
      <div class="kv"><span>Status</span><span class="mono" id="wyState">--</span></div>
      <div class="kv"><span>Home Assistant Peer</span><span class="mono" id="wyPeer">--</span></div>
      <div class="kv"><span>Endpoint</span><span class="mono" id="wyAddr">--</span></div>
      <div class="kv"><span>mDNS Hostname</span><span class="mono" id="wyHost">--</span></div>
      <div class="kv"><span>Pings / TX / RX Chunks</span><span class="mono" id="wyStats">--</span></div>
      <div class="kv"><span>Last STT Transcript</span><span id="wyStt">--</span></div>
      <div class="kv"><span>Last Assistant Reply</span><span id="wyTts">--</span></div>
      <div class="kv"><span>Last Error</span><span style="color:var(--danger)" id="wyErr">--</span></div>
      <div class="btn-row">
        <button class="btn primary" onclick="sendCtrl({wyoming_listen:true})">Trigger Voice Listen Now</button>
      </div>
      <div class="note">
        In Home Assistant go to <b>Settings &rarr; Devices &amp; Services &rarr; Add Integration &rarr; Wyoming Protocol</b>.
        RIG Hover advertises <code>_wyoming._tcp</code> via mDNS automatically, or enter the IP and Port above manually.
      </div>
      <h3 style="margin-top:14px;">MCP Server (Home Assistant Tools)</h3>
      <div class="kv"><span>Streamable HTTP URL</span><span class="mono" id="mcpUrl">--</span></div>
      <div class="kv"><span>Exposed Tools</span><span class="mono" id="mcpTools">--</span></div>
      <div class="note">
        In Home Assistant go to <b>Settings &rarr; Devices &amp; Services &rarr; Add Integration &rarr; Model Context Protocol</b>
        and enter the Streamable HTTP URL above to let Assist control movement, head angle, mode, emotions, and volume.
      </div>
    </div>

    <div class="card">
      <h2>Wyoming Configuration</h2>
      <div class="field"><label>Satellite Name</label><input type="text" id="wy_name" value="RIG Hover"></div>
      <div class="field"><label>Area (Optional)</label><input type="text" id="wy_area" placeholder="e.g. Living Room"></div>
      <div class="field"><label>TCP Port</label><input type="number" id="wy_port" min="1024" max="65535" value="10700"></div>
      <div class="field">
        <label>Wake Word Mode</label>
        <select id="wy_wake">
          <option value="2">On-Device microWakeWord (Hey Kira Jiya)</option>
          <option value="1">Home Assistant Wake Word (Continuous Streaming)</option>
          <option value="0">Manual Trigger Only (Button / Web UI)</option>
        </select>
      </div>
      <div class="btn-row">
        <button class="btn primary" onclick="saveWyoming()">Apply &amp; Save Wyoming Config</button>
      </div>

      <h3 style="margin-top:14px;">On-Device microWakeWord (TFLite Micro)</h3>
      <div class="kv"><span>Wake Word Model</span><span class="mono" id="wwName">--</span></div>
      <div class="kv"><span>Detector State</span><span class="mono" id="wwState">--</span></div>
      <div class="kv"><span>Detections / Inference</span><span class="mono" id="wwStats">--</span></div>
      <div class="kv"><span>Tensor Arena (PSRAM)</span><span class="mono" id="wwArena">--</span></div>
      <div class="kv"><span>Probability (Avg / 2s Peak)</span><span class="mono" id="wwProbText">0% / 0%</span></div>
      <div class="bar-wrap" style="margin:6px 0 10px 0;position:relative;">
        <div class="bar-fill" id="wwProbBar" style="left:0;width:0%;"></div>
        <div id="wwCutoffMark" style="position:absolute;top:0;bottom:0;left:85%;width:2px;background:var(--warn);"></div>
      </div>
      <div class="param-list">
        <div class="param">
          <label>Probability Cutoff</label>
          <input type="range" id="ww_cutoff_r" min="0.10" max="0.99" step="0.01" value="0.85" oninput="$('ww_cutoff_n').value=this.value;$('wwCutoffMark').style.left=(this.value*100)+'%'">
          <input type="number" id="ww_cutoff_n" min="0.10" max="0.99" step="0.01" value="0.85" oninput="$('ww_cutoff_r').value=this.value;$('wwCutoffMark').style.left=(this.value*100)+'%'">
        </div>
        <div class="param">
          <label>Sliding Window (frames)</label>
          <input type="range" id="ww_win_r" min="1" max="20" step="1" value="5" oninput="$('ww_win_n').value=this.value">
          <input type="number" id="ww_win_n" min="1" max="20" step="1" value="5" oninput="$('ww_win_r').value=this.value">
        </div>
      </div>
      <div class="btn-row">
        <button class="btn primary" onclick="saveWakeWord()">Apply &amp; Save Wake Word Tuning</button>
      </div>
      <div class="note">
        Lower the <b>Probability Cutoff</b> if &ldquo;Hey Kira Jiya&rdquo; misses triggers, or raise it / increase <b>Sliding Window</b> if you get false wakes. Runs 100% locally on ESP32-S3 with zero idle Wi-Fi streaming.
      </div>
      <h3>System Info</h3>
      <div class="kv"><span>Wi-Fi SSID / IP</span><span class="mono" id="sysNet">--</span></div>
      <div class="kv"><span>Free Heap (Int / PSRAM)</span><span class="mono" id="sysHeap">--</span></div>
      <div class="kv"><span>Uptime</span><span class="mono" id="sysUp">--</span></div>
      <div class="btn-row">
        <button class="btn danger" onclick="if(confirm('Reboot RIG Hover?'))sendCtrl({reboot:true})">Reboot Device</button>
      </div>
    </div>
  </div>
</section>

<!-- ==================== TAB 5: ESP-NOW REMOTE ==================== -->
<section id="tab-rc" class="tab">
  <div class="grid">
    <div class="card">
      <h2>ForgeVolt Transmitter Link</h2>
      <div class="kv"><span>Link State</span><span class="mono" id="rcState">--</span></div>
      <div class="kv"><span>Transmitter Name / Type</span><span class="mono" id="rcPeer">--</span></div>
      <div class="kv"><span>Peer MAC</span><span class="mono" id="rcMac">--</span></div>
      <div class="kv"><span>Active Radio Channel</span><span class="mono" id="rcChan">--</span></div>
      <div class="kv"><span>RX Frames / TX Telemetry</span><span class="mono" id="rcPkts">--</span></div>
      <div class="kv"><span>Last Packet Age</span><span class="mono" id="rcAge">--</span></div>
      <div class="note" id="rcChanNote">
        ESP-NOW shares the Wi-Fi radio channel. Keep your Wi-Fi router on <b>Channel 1</b> (ForgeVolt Transmitter default) or set <code>cDefaultWifiChannel</code> on your Transmitter to match the Active Radio Channel above.
      </div>
      <h3>Live Stick &amp; Switch Monitor</h3>
      <div id="rcBars" class="param-list"></div>
      <div class="btn-row" id="rcSwRow"></div>
    </div>

    <div class="card">
      <h2>ESP-NOW Mapping &amp; Settings</h2>
      <div class="toggle-row"><span>Enable ESP-NOW Receiver</span><input type="checkbox" id="rc_enabled"></div>
      <div class="toggle-row"><span>Invert Drive (LY)</span><input type="checkbox" id="rc_inv_drv"></div>
      <div class="toggle-row"><span>Invert Turn (RX / LZ)</span><input type="checkbox" id="rc_inv_trn"></div>
      <div class="toggle-row"><span>Invert Head (LX / IMU)</span><input type="checkbox" id="rc_inv_hd"></div>
      <div class="field" style="margin-top:8px;"><label>Stick Deadzone (0-400)</label><input type="number" id="rc_dz" min="0" max="400" value="60"></div>
      <div class="field"><label>Slow Mode Scale (0.1-1.0)</label><input type="number" id="rc_slow" min="0.1" max="1" step="0.05" value="0.55"></div>
      <div class="field"><label>Head Sensitivity</label><input type="number" id="rc_hsens" min="0.1" max="3" step="0.1" value="1.0"></div>
      <div class="field"><label>IMU Tilt Gain</label><input type="number" id="rc_igain" min="0.2" max="5" step="0.1" value="1.6"></div>
      <div class="btn-row">
        <button class="btn primary" onclick="saveEspNow()">Apply &amp; Save ESP-NOW Config</button>
      </div>
      <h3>Transmitter Controls (RCProtocol v1)</h3>
      <div class="kv"><span>Left Stick Y (LY)</span><span>Drive Forward/Back (or Gimbal Pitch)</span></div>
      <div class="kv"><span>Right X (2-Joy) / Left Z (1-Joy)</span><span>Body Turn (Yaw)</span></div>
      <div class="kv"><span>Left Stick X (LX)</span><span>Head Pan (-75&deg; .. +75&deg;)</span></div>
      <div class="kv"><span>Switch 1 / 2 / 3 / 4</span><span>Menu / Car-Gimbal / IMU Tilt / Turbo</span></div>
      <div class="kv"><span>Btn L / Btn R</span><span>Center Head / HA Voice (or Spin)</span></div>
    </div>
  </div>
</section>
</main>

<div class="toast" id="toast"></div>

<script>
const $=id=>document.getElementById(id);
let lastStatus=null, lastConfig=null, pollTimer=null, pollMs=100, statusInFlight=false;
let estopState=false, estopLockUntil=0, sweepState=false, activeDrive={vx:0,vyaw:0};
let liveCtrlInFlight=false, liveCtrlPending=null, liveCtrlAbort=null, liveCtrlTimer=null, lastLiveSendMs=0;
const scopeData={pitch:[],ref:[],dq:[],u:[],vel:[],head:[]};
const MAX_PTS=180;

function toast(msg){
  const t=$('toast'); t.textContent=msg; t.classList.add('show');
  clearTimeout(t._tm); t._tm=setTimeout(()=>t.classList.remove('show'),2000);
}
function openTab(name,btn){
  document.querySelectorAll('.tab').forEach(el=>el.classList.remove('active'));
  document.querySelectorAll('nav button').forEach(b=>b.classList.remove('active'));
  $('tab-'+name).classList.add('active'); btn.classList.add('active');
}

// Parameter slider builder
const PARAM_DEFS={
  pLqr:[
    ['balance','lqr_k0','LQR K0 (Pos)',0,3000,10],
    ['balance','lqr_k1','LQR K1 (Vel)',0,40,0.2],
    ['balance','lqr_k2','LQR K2 (Pitch)',0,80,0.5],
    ['balance','lqr_k3','LQR K3 (Rate dq)',0,5,0.02],
  ],
  pPid:[
    ['balance','pid_pos_kp','Pos Kp',0,150,1],
    ['balance','pid_pos_kd','Pos Kd',0,20,0.1],
    ['balance','pid_vel_kp','Vel Kp',0,2,0.01],
    ['balance','pid_vel_ki','Vel Ki',0,0.2,0.002],
    ['balance','pid_pit_kp','Pitch Kp',0,60,0.5],
    ['balance','pid_pit_kd','Pitch Kd',0,10,0.05],
    ['balance','dq_u_max','dq Term Max',0,300,5],
  ],
  pBalCore:[
    ['balance','imu_zero','Pitch Zero (deg)',-12,12,0.1],
    ['balance','head_pitch_comp_cos','Head CG Cos Comp',0,2,0.05],
    ['balance','head_pitch_comp_sin','Head CG Sin Comp',-5,5,0.1],
    ['balance','deadzone_thresh','Deadzone Thresh',0,80,1],
    ['balance','deadzone_boost','Deadzone Boost',0,50,1],
    ['balance','max_balance_torque','Max Torque',100,1200,20],
    ['balance','lp_vel','Wheel Vel LPF',0,0.95,0.02],
    ['balance','pos_hold_max_err','Pos Hold Max (m)',0.1,2.0,0.05],
  ],
  pDrive:[
    ['drive','k_yaw','Yaw Kp',0,15,0.2],
    ['drive','max_yaw_torque','Max Yaw Torque',10,300,5],
    ['drive','yaw_hold_timeout_ms','Yaw Hold (ms)',200,10000,100],
    ['drive','max_drive_vx','Max Drive Speed',10,200,5],
    ['drive','max_drive_vyaw','Max Turn (deg/s)',20,300,5],
    ['drive','drive_smooth_alpha','Drive Smoothing',0.05,1.0,0.05],
  ],
  pSafety:[
    ['safety','fall_pitch_deg','Fall Pitch (deg)',25,85,1],
    ['safety','fall_roll_deg','Fall Roll (deg)',20,80,1],
    ['safety','stand_pitch_deg','Stand Pitch (deg)',2,20,0.5],
    ['safety','stand_roll_deg','Stand Roll (deg)',2,20,0.5],
    ['safety','fall_hold_ms','Fall Hold (ms)',100,2000,50],
    ['safety','stand_hold_ms','Stand Hold (ms)',200,4000,100],
    ['safety','pickup_vel_limit','Pickup Vel Limit',100,800,10],
  ],
  pGimbal:[
    ['gimbal','kp','Gimbal Kp',0,100,1],
    ['gimbal','kd','Gimbal Kd',0,15,0.1],
    ['gimbal','ff','Gravity FF',-400,400,5],
    ['gimbal','max_torque','Max Torque',50,800,10],
    ['gimbal','detent_kp','Detent Kp',0,5,0.1],
    ['gimbal','detent_max_torque','Detent Max Torq',10,200,5],
  ],
  pHead:[
    ['head','center_raw','Center Trim (raw)',1200,1800,2],
    ['head','ticks_per_deg','Scale (ticks/deg)',5,18,0.1],
    ['head','speed','Servo Speed',100,3000,50],
    ['head','min_deg','Min Angle (deg)',-110,0,1],
    ['head','max_deg','Max Angle (deg)',0,110,1],
    ['head','smooth_alpha','Smoothing Alpha',0.02,1.0,0.02],
    ['head','max_dps','Max Slew (deg/s)',20,1000,10],
    ['head','turn_look_gain','Auto-Look Gain',-1.0,1.0,0.05],
    ['balance','head_pitch_comp_cos','CG Pitch Cos',0,2,0.05],
    ['balance','head_pitch_comp_sin','CG Pitch Sin',-5,5,0.1],
  ]
};

function buildParamUIs(){
  for(const [cid,defs] of Object.entries(PARAM_DEFS)){
    const el=$(cid); el.innerHTML='';
    defs.forEach(([sec,key,label,min,max,step])=>{
      const uid=`p_${cid}_${sec}_${key}`;
      const row=document.createElement('div'); row.className='param';
      row.innerHTML=`<label>${label}</label>
        <input type="range" id="${uid}_r" min="${min}" max="${max}" step="${step}" data-sec="${sec}" data-key="${key}">
        <input type="number" id="${uid}_n" step="${step}" data-sec="${sec}" data-key="${key}">`;
      const r=row.querySelector('input[type=range]');
      const n=row.querySelector('input[type=number]');
      r.addEventListener('input',()=>{n.value=r.value;});
      r.addEventListener('change',()=>{n.value=r.value; patchCfg(sec,{[key]:parseFloat(r.value)});});
      n.addEventListener('change',()=>{r.value=n.value; patchCfg(sec,{[key]:parseFloat(n.value)});});
      el.appendChild(row);
    });
  }
}

function syncConfigToInputs(cfg){
  lastConfig=cfg;
  for(const [cid,defs] of Object.entries(PARAM_DEFS)){
    defs.forEach(([sec,key])=>{
      if(!cfg[sec]||cfg[sec][key]===undefined) return;
      const uid=`p_${cid}_${sec}_${key}`;
      const r=$(uid+'_r'), n=$(uid+'_n');
      const v=cfg[sec][key];
      if(r && document.activeElement!==r) r.value=v;
      if(n && document.activeElement!==n) n.value=Number(v).toFixed(String(v).includes('.')?3:0).replace(/\.?0+$/,'')||0;
    });
  }
  if(cfg.balance){
    $('cfg_balance_algo').value=cfg.balance.algo;
    $('cfg_pos_hold').checked=!!cfg.balance.pos_hold_enable;
  }
  if(cfg.head){
    $('cfg_head_invert').checked=!!cfg.head.invert;
    $('cfg_head_torque').checked=!!cfg.head.torque_enable;
    $('qHeadSlider').min=cfg.head.min_deg; $('qHeadSlider').max=cfg.head.max_deg;
    $('hTgtSlider').min=cfg.head.min_deg; $('hTgtSlider').max=cfg.head.max_deg;
  }
  if(cfg.wyoming){
    $('wy_name').value=cfg.wyoming.name||'RIG Hover';
    $('wy_area').value=cfg.wyoming.area||'';
    $('wy_port').value=cfg.wyoming.port||10700;
    $('wy_wake').value=(cfg.wyoming.wake_mode!==undefined)?cfg.wyoming.wake_mode:2;
  }
  if(cfg.wake_word){
    const c=cfg.wake_word.cutoff!==undefined?cfg.wake_word.cutoff:0.85;
    const w=cfg.wake_word.window!==undefined?cfg.wake_word.window:5;
    if(document.activeElement!==$('ww_cutoff_r')) $('ww_cutoff_r').value=c.toFixed(2);
    if(document.activeElement!==$('ww_cutoff_n')) $('ww_cutoff_n').value=c.toFixed(2);
    if(document.activeElement!==$('ww_win_r')) $('ww_win_r').value=w;
    if(document.activeElement!==$('ww_win_n')) $('ww_win_n').value=w;
    $('wwCutoffMark').style.left=(c*100)+'%';
  }
  if(cfg.espnow){
    $('rc_enabled').checked=!!cfg.espnow.enabled;
    $('rc_inv_drv').checked=!!cfg.espnow.invert_drive;
    $('rc_inv_trn').checked=!!cfg.espnow.invert_turn;
    $('rc_inv_hd').checked=!!cfg.espnow.invert_head;
    $('rc_dz').value=cfg.espnow.deadzone;
    $('rc_slow').value=cfg.espnow.slow_scale;
    $('rc_hsens').value=cfg.espnow.head_sensitivity;
    $('rc_igain').value=cfg.espnow.imu_tilt_gain;
  }
}

async function loadConfig(){
  try{
    const r=await fetch('/api/config');
    const cfg=await r.json();
    syncConfigToInputs(cfg);
  }catch(e){toast('Config load failed');}
}

async function patchCfg(sec,obj){
  try{
    const r=await fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({[sec]:obj})});
    if(r.ok){
      const res=await r.json();
      if(res.config) syncConfigToInputs(res.config);
      toast('Updated '+sec);
    }
  }catch(e){toast('Update error');}
}

async function saveNvs(){
  const r=await fetch('/api/config/save',{method:'POST'});
  toast(r.ok?'Saved tuning to Flash (NVS)':'Save failed');
}
async function resetDefaults(){
  if(!confirm('Reset all balance & head tuning to factory defaults?')) return;
  const r=await fetch('/api/config/reset',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({save:true})});
  if(r.ok){await loadConfig(); toast('Factory defaults restored');}
}
function exportJson(){
  if(!lastConfig) return;
  const blob=new Blob([JSON.stringify(lastConfig,null,2)],{type:'application/json'});
  const a=document.createElement('a'); a.href=URL.createObjectURL(blob); a.download='rig-hover-tuning.json'; a.click();
}
function importJson(inp){
  const f=inp.files[0]; if(!f) return;
  const rd=new FileReader();
  rd.onload=async()=>{
    try{
      const obj=JSON.parse(rd.result);
      const r=await fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(obj)});
      if(r.ok){await loadConfig(); toast('Imported config (click Save to persist)');}
    }catch(e){toast('Invalid JSON');}
  };
  rd.readAsText(f); inp.value='';
}

async function fetchWithTimeout(url,opts={},ms=2500){
  const ac=new AbortController();
  const tm=setTimeout(()=>ac.abort(),ms);
  try{
    return await fetch(url,{...opts,signal:ac.signal});
  }finally{clearTimeout(tm);}
}

async function sendCtrl(payload,timeoutMs=2500){
  try{
    const r=await fetchWithTimeout('/api/control',{
      method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)
    },timeoutMs);
    if(!r.ok) return null;
    try{return await r.json();}catch(e){return {ok:true};}
  }catch(e){return null;}
}

// Single-flight coalescing sender for continuous slider / joystick controls
function queueLiveCtrl(patch){
  liveCtrlPending=Object.assign(liveCtrlPending||{},patch);
  if(liveCtrlInFlight||liveCtrlTimer) return;
  const wait=Math.max(0,40-(Date.now()-lastLiveSendMs));
  if(wait>0){
    liveCtrlTimer=setTimeout(()=>{liveCtrlTimer=null;flushLiveCtrl();},wait);
  }else{
    flushLiveCtrl();
  }
}

async function flushLiveCtrl(){
  if(liveCtrlInFlight||!liveCtrlPending) return;
  const payload=liveCtrlPending;
  liveCtrlPending=null;
  liveCtrlInFlight=true;
  lastLiveSendMs=Date.now();
  const ac=new AbortController();
  liveCtrlAbort=ac;
  const tm=setTimeout(()=>ac.abort(),2500);
  try{
    await fetch('/api/control',{
      method:'POST',headers:{'Content-Type':'application/json'},
      body:JSON.stringify(payload),signal:ac.signal
    });
  }catch(e){}
  finally{
    clearTimeout(tm);
    if(liveCtrlAbort===ac) liveCtrlAbort=null;
    liveCtrlInFlight=false;
    if(liveCtrlPending&&!liveCtrlTimer){
      const wait=Math.max(0,40-(Date.now()-lastLiveSendMs));
      liveCtrlTimer=setTimeout(()=>{liveCtrlTimer=null;flushLiveCtrl();},wait);
    }
  }
}

function updateEstopUi(active){
  estopState=!!active;
  $('estopBtn').className='estop-btn'+(estopState?' active':'');
  $('estopBtn').textContent=estopState?'E-STOP ACTIVE (CLICK TO CLEAR)':'E-STOP';
  if(estopState){
    const bs=$('bState');
    bs.textContent='E-STOP'; bs.className='badge danger';
  }
}

async function toggleEstop(){
  const next=!estopState;
  estopLockUntil=Date.now()+1000;
  if(next){
    // Cancel any active drive/head streams immediately before sending E-STOP
    keysDown.clear();
    joyDragging=false; joyX=0; joyY=0; drawJoy();
    activeDrive={vx:0,vyaw:0};
    $('drvReadout').textContent='vx:0 vyaw:0';
    liveCtrlPending=null;
    if(liveCtrlTimer){clearTimeout(liveCtrlTimer);liveCtrlTimer=null;}
    if(liveCtrlAbort){try{liveCtrlAbort.abort();}catch(e){}}
  }
  updateEstopUi(next);
  let res=await sendCtrl({estop:next,stop:true},2500);
  if(!res){res=await sendCtrl({estop:next,stop:true},2500);}
  if(res&&res.ok){
    if(typeof res.estop==='boolean') updateEstopUi(res.estop);
    toast(estopState?'E-STOP ENGAGED — motors shut down':'E-STOP cleared');
  }else{
    toast('E-STOP request failed — check robot connection!');
  }
}

function setHeadLive(val){
  let v=parseFloat(val);
  if(Number.isNaN(v)) return;
  const mn=parseFloat($('qHeadSlider').min);
  const mx=parseFloat($('qHeadSlider').max);
  if(!Number.isNaN(mn)&&!Number.isNaN(mx)) v=Math.max(mn,Math.min(mx,v));
  $('qHeadSlider').value=v; $('qHeadNum').value=v;
  $('hTgtSlider').value=v; $('hTgtNum').value=v;
  queueLiveCtrl({head:v});
}
function setGimbalLive(val){
  const v=parseFloat(val);
  if(Number.isNaN(v)) return;
  $('qGimbalSlider').value=v; $('qGimbalNum').value=v;
  queueLiveCtrl({gimbal_pitch:v});
}
function toggleSweep(){
  sweepState=!sweepState;
  sendCtrl({head_sweep:sweepState});
  toast(sweepState?'Head sweep ON':'Head sweep OFF');
}
async function saveWyoming(){
  await patchCfg('wyoming',{
    name:$('wy_name').value.trim()||'RIG Hover',
    area:$('wy_area').value.trim(),
    port:parseInt($('wy_port').value)||10700,
    wake_mode:Number.isNaN(parseInt($('wy_wake').value))?2:parseInt($('wy_wake').value)
  });
  toast('Wyoming settings saved');
}
async function saveWakeWord(){
  await patchCfg('wake_word',{
    cutoff:parseFloat($('ww_cutoff_n').value)||0.85,
    window:parseInt($('ww_win_n').value)||5
  });
  toast('Wake word tuning saved');
}
async function saveEspNow(){
  await patchCfg('espnow',{
    enabled:$('rc_enabled').checked,
    invert_drive:$('rc_inv_drv').checked,
    invert_turn:$('rc_inv_trn').checked,
    invert_head:$('rc_inv_hd').checked,
    deadzone:parseInt($('rc_dz').value)||60,
    slow_scale:parseFloat($('rc_slow').value)||0.55,
    head_sensitivity:parseFloat($('rc_hsens').value)||1.0,
    imu_tilt_gain:parseFloat($('rc_igain').value)||1.6
  });
  toast('ESP-NOW settings saved');
}

// Virtual Joystick
const joyCv=$('joyCanvas'), joyCtx=joyCv.getContext('2d');
let joyDragging=false, joyX=0, joyY=0;
function drawJoy(){
  const w=joyCv.width,h=joyCv.height,cx=w/2,cy=h/2,R=w/2-18;
  joyCtx.clearRect(0,0,w,h);
  joyCtx.strokeStyle='#2d3646'; joyCtx.lineWidth=1;
  joyCtx.beginPath(); joyCtx.arc(cx,cy,R,0,Math.PI*2); joyCtx.stroke();
  joyCtx.beginPath(); joyCtx.arc(cx,cy,R*0.5,0,Math.PI*2); joyCtx.stroke();
  joyCtx.beginPath(); joyCtx.moveTo(cx,14); joyCtx.lineTo(cx,h-14); joyCtx.moveTo(14,cy); joyCtx.lineTo(w-14,cy); joyCtx.stroke();
  const kx=cx+joyX*R, ky=cy-joyY*R;
  joyCtx.strokeStyle='rgba(0,212,255,.5)'; joyCtx.lineWidth=3;
  joyCtx.beginPath(); joyCtx.moveTo(cx,cy); joyCtx.lineTo(kx,ky); joyCtx.stroke();
  joyCtx.fillStyle='#00d4ff'; joyCtx.beginPath(); joyCtx.arc(kx,ky,18,0,Math.PI*2); joyCtx.fill();
  joyCtx.fillStyle='#061018'; joyCtx.beginPath(); joyCtx.arc(kx,ky,6,0,Math.PI*2); joyCtx.fill();
}
function updateJoyFromEvent(e){
  const rect=joyCv.getBoundingClientRect();
  const pt=e.touches?e.touches[0]:e;
  const R=rect.width/2-18;
  let dx=(pt.clientX-rect.left-rect.width/2)/R;
  let dy=-(pt.clientY-rect.top-rect.height/2)/R;
  const mag=Math.hypot(dx,dy);
  if(mag>1){dx/=mag;dy/=mag;}
  joyX=dx; joyY=dy; drawJoy();
  const maxVx=lastConfig&&lastConfig.drive?lastConfig.drive.max_drive_vx:80;
  const maxVy=lastConfig&&lastConfig.drive?lastConfig.drive.max_drive_vyaw:120;
  activeDrive={vx:dy*maxVx, vyaw:-dx*maxVy};
  $('drvReadout').textContent=`vx:${activeDrive.vx.toFixed(0)} vyaw:${activeDrive.vyaw.toFixed(0)}`;
  queueLiveCtrl({drive:activeDrive});
}
function releaseJoy(){
  joyDragging=false; joyX=0; joyY=0; drawJoy();
  activeDrive={vx:0,vyaw:0};
  $('drvReadout').textContent='vx:0 vyaw:0';
  if(liveCtrlPending) delete liveCtrlPending.drive;
  sendCtrl({stop:true});
}
joyCv.addEventListener('pointerdown',e=>{
  if(document.activeElement&&document.activeElement.blur) document.activeElement.blur();
  joyCv.setPointerCapture(e.pointerId);joyDragging=true;updateJoyFromEvent(e);
});
joyCv.addEventListener('pointermove',e=>{if(joyDragging)updateJoyFromEvent(e);});
joyCv.addEventListener('pointerup',releaseJoy);
joyCv.addEventListener('pointercancel',releaseJoy);
setInterval(()=>{if(joyDragging||keysDown.size>0)queueLiveCtrl({drive:activeDrive});},120);

// Keyboard driving
const keysDown=new Set();
function isTextEntryFocused(){
  const ae=document.activeElement;
  if(!ae) return false;
  if(ae.tagName==='TEXTAREA'||ae.tagName==='SELECT') return true;
  if(ae.tagName==='INPUT'){
    const t=(ae.type||'text').toLowerCase();
    return !['range','checkbox','radio','button','submit'].includes(t);
  }
  return false;
}
function computeKeyDrive(){
  let y=0,x=0;
  if(keysDown.has('KeyW')||keysDown.has('ArrowUp')) y+=1;
  if(keysDown.has('KeyS')||keysDown.has('ArrowDown')) y-=1;
  if(keysDown.has('KeyD')||keysDown.has('ArrowRight')) x+=1;
  if(keysDown.has('KeyA')||keysDown.has('ArrowLeft')) x-=1;
  joyX=x*0.8; joyY=y*0.8; drawJoy();
  const maxVx=lastConfig&&lastConfig.drive?lastConfig.drive.max_drive_vx:80;
  const maxVy=lastConfig&&lastConfig.drive?lastConfig.drive.max_drive_vyaw:120;
  activeDrive={vx:y*maxVx*0.75, vyaw:-x*maxVy*0.75};
  $('drvReadout').textContent=`vx:${activeDrive.vx.toFixed(0)} vyaw:${activeDrive.vyaw.toFixed(0)}`;
  if(y===0&&x===0){
    if(liveCtrlPending) delete liveCtrlPending.drive;
    sendCtrl({stop:true});
  }else{
    queueLiveCtrl({drive:activeDrive});
  }
}
window.addEventListener('keydown',e=>{
  if(e.code==='Escape'){
    if(document.activeElement&&document.activeElement.blur) document.activeElement.blur();
    keysDown.clear(); releaseJoy(); return;
  }
  if(isTextEntryFocused()) return;
  if(['KeyW','KeyA','KeyS','KeyD','ArrowUp','ArrowDown','ArrowLeft','ArrowRight'].includes(e.code)){
    e.preventDefault();
    if(document.activeElement&&document.activeElement.tagName==='INPUT'&&document.activeElement.blur) document.activeElement.blur();
    if(!keysDown.has(e.code)){keysDown.add(e.code);computeKeyDrive();}
  }else if(e.code==='KeyQ'){e.preventDefault();setHeadLive((parseFloat($('qHeadNum').value)||0)+10);}
  else if(e.code==='KeyE'){e.preventDefault();setHeadLive((parseFloat($('qHeadNum').value)||0)-10);}
  else if(e.code==='Space'){e.preventDefault();keysDown.clear();releaseJoy();}
});
window.addEventListener('keyup',e=>{
  if(keysDown.delete(e.code)) computeKeyDrive();
});
window.addEventListener('blur',()=>{
  if(keysDown.size>0||joyDragging){keysDown.clear();releaseJoy();}
});

// Head Gauge drawing
function drawHeadGauge(actual,target){
  const cv=$('headGauge'), ctx=cv.getContext('2d'), w=cv.width, h=cv.height;
  ctx.clearRect(0,0,w,h);
  const cx=w/2, cy=h-18, R=95;
  ctx.strokeStyle='#2d3646'; ctx.lineWidth=10;
  ctx.beginPath(); ctx.arc(cx,cy,R,Math.PI,0,false); ctx.stroke();
  const toRad=deg=>(-Math.PI/2)-(deg*Math.PI/180);
  // Target needle (amber)
  const tr=toRad(target);
  ctx.strokeStyle='#d29922'; ctx.lineWidth=3; ctx.setLineDash([4,4]);
  ctx.beginPath(); ctx.moveTo(cx,cy); ctx.lineTo(cx+Math.cos(tr)*(R+4),cy+Math.sin(tr)*(R+4)); ctx.stroke();
  ctx.setLineDash([]);
  // Actual needle (cyan)
  const ar=toRad(actual);
  ctx.strokeStyle='#00d4ff'; ctx.lineWidth=5;
  ctx.beginPath(); ctx.moveTo(cx,cy); ctx.lineTo(cx+Math.cos(ar)*(R-8),cy+Math.sin(ar)*(R-8)); ctx.stroke();
  ctx.fillStyle='#e6edf3'; ctx.beginPath(); ctx.arc(cx,cy,7,0,Math.PI*2); ctx.fill();
  ctx.fillStyle='#8b949e'; ctx.font='11px monospace'; ctx.textAlign='center';
  ctx.fillText(`Actual: ${actual.toFixed(1)}°   Target: ${target.toFixed(1)}°`,cx,18);
}

// Live Oscilloscope
function clearScope(){for(const k in scopeData) scopeData[k]=[]; drawScope();}
function pushScope(st){
  const add=(arr,v)=>{arr.push(v);if(arr.length>MAX_PTS)arr.shift();};
  add(scopeData.pitch,st.imu.pitch);
  add(scopeData.ref,st.imu.pitch_ref);
  add(scopeData.dq,st.imu.dq/5.0);
  add(scopeData.u,st.wheels.balance_u/10.0);
  add(scopeData.vel,st.wheels.vx_avg/2.0);
  add(scopeData.head,st.head.actual);
  drawScope();
}
function drawScope(){
  const cv=$('scopeCanvas'), ctx=cv.getContext('2d'), w=cv.width, h=cv.height;
  ctx.clearRect(0,0,w,h);
  // Grid
  ctx.strokeStyle='#1c2533'; ctx.lineWidth=1;
  for(let y=0;y<=4;y++){const py=y*(h/4);ctx.beginPath();ctx.moveTo(0,py);ctx.lineTo(w,py);ctx.stroke();}
  ctx.strokeStyle='#2f3c50'; ctx.beginPath(); ctx.moveTo(0,h/2); ctx.lineTo(w,h/2); ctx.stroke();
  const range=60;
  const traces=[
    ['trPitch','pitch','#00d4ff'],['trRef','ref','#d29922'],['trDq','dq','#bc8cff'],
    ['trU','u','#f85149'],['trVel','vel','#3fb950'],['trHead','head','#ff9f43']
  ];
  traces.forEach(([chk,key,col])=>{
    if(!$(chk).checked) return;
    const arr=scopeData[key]; if(arr.length<2) return;
    ctx.strokeStyle=col; ctx.lineWidth=1.8; ctx.beginPath();
    for(let i=0;i<arr.length;i++){
      const x=(i/(MAX_PTS-1))*w;
      const y=h/2-(arr[i]/range)*(h/2-8);
      if(i===0) ctx.moveTo(x,y); else ctx.lineTo(x,y);
    }
    ctx.stroke();
  });
}

function renderRcBars(rc){
  const axes=[['LX',rc.lx],['LY',rc.ly],['LZ',rc.lz],['RX',rc.rx],['RY',rc.ry],['RZ',rc.rz],
              ['IMU X',rc.angle_x*10],['IMU Y',rc.angle_y*10]];
  const el=$('rcBars');
  el.innerHTML=axes.map(([lbl,v])=>{
    const pct=Math.max(-100,Math.min(100,v/10));
    const left=pct>=0?50:50+pct/2, width=Math.abs(pct)/2;
    const txt=lbl.startsWith('IMU')?(v/10).toFixed(1)+'°':v;
    return `<div class="param" style="grid-template-columns:55px 1fr 56px;"><label>${lbl}</label>
      <div class="bar-wrap"><div class="bar-fill" style="left:${left}%;width:${width}%"></div></div>
      <span class="mono" style="text-align:right">${txt}</span></div>`;
  }).join('');
  const sw=[['S1 Menu',rc.sw1],['S2 Mode',rc.sw2],['S3 Tilt',rc.sw3],['S4 Turbo',rc.sw4],
            ['Btn L',rc.btn_l],['Btn R',rc.btn_r]];
  $('rcSwRow').innerHTML=sw.map(([l,on])=>`<span class="badge ${on?'ok':''}">${l}: ${on?'ON':'OFF'}</span>`).join('');
}

async function pollStatus(){
  if(statusInFlight) return;
  statusInFlight=true;
  try{
    const r=await fetchWithTimeout('/api/status',{},2000);
    if(!r.ok) return;
    const s=await r.json();
    lastStatus=s;
    if(Date.now()>=estopLockUntil){
      updateEstopUi(s.state.estop);
    }
    sweepState=s.head.sweep;

    // Top badges
    const bs=$('bState');
    if(estopState){bs.textContent='E-STOP';bs.className='badge danger';}
    else if(s.state.control_mode===1){bs.textContent='GIMBAL';bs.className='badge warn';}
    else if(s.state.robot_state===1){bs.textContent='BALANCING';bs.className='badge ok';}
    else{bs.textContent='STANDBY / FALLEN';bs.className='badge';}

    $('btnModeCar').className='btn'+(s.state.control_mode===0?' primary':'');
    $('btnModeGimbal').className='btn'+(s.state.control_mode===1?' primary':'');
    $('bBatt').textContent=`${s.power.voltage.toFixed(2)}V (${s.power.battery_pct}%)`;
    $('bBatt').className='badge '+(s.power.battery_pct>25?'ok':'danger');
    $('bWifi').textContent=`Ch${s.system.channel} ${s.system.rssi}dBm`;

    // Telemetry metrics
    $('mPitch').textContent=s.imu.pitch.toFixed(2)+'°';
    $('mPitchRef').textContent='ref '+s.imu.pitch_ref.toFixed(2)+'°';
    $('mRoll').textContent=s.imu.roll.toFixed(2)+'°';
    $('mImuInit').textContent=s.imu.init?'IMU OK':'Calibrating';
    $('mYaw').textContent=s.imu.yaw.toFixed(1)+'°';
    $('mDq').textContent='dq '+s.imu.dq.toFixed(1);
    $('mHead').textContent=s.head.actual.toFixed(1)+'°';
    $('mHeadTgt').textContent='tgt '+s.head.target.toFixed(1)+'°';
    $('mVel').textContent=s.wheels.vx_avg.toFixed(1);
    $('mWheelX').textContent='x '+s.wheels.x.toFixed(2)+'m';
    $('mTor').textContent=`${s.wheels.tor1.toFixed(0)}/${s.wheels.tor2.toFixed(0)}`;
    $('mBalU').textContent='u '+s.wheels.balance_u.toFixed(0);
    if(document.activeElement!==$('volSlider')){$('volSlider').value=s.system.volume; $('volVal').textContent=s.system.volume+'%';}

    drawHeadGauge(s.head.actual,s.head.target);
    pushScope(s);

    // Wyoming
    if(s.wyoming){
      const w=s.wyoming;
      $('bHa').textContent=w.satellite_running?'HA: Ready':(w.ha_connected?'HA: Conn':'HA: Wait');
      $('bHa').className='badge '+(w.satellite_running?'ok':'warn');
      $('wyState').textContent=w.state;
      $('wyPeer').textContent=w.peer_ip||'Not connected';
      $('wyAddr').textContent=`${s.system.ip}:${w.port}`;
      $('wyHost').textContent=`${w.hostname}.local`;
      $('wyStats').textContent=`${w.pings} / ${w.tx_chunks} / ${w.rx_chunks}`;
      $('wyStt').textContent=w.last_transcript||'--';
      $('wyTts').textContent=w.last_response||'--';
      $('wyErr').textContent=w.last_error||'None';
    }
    if(s.wake_word){
      const ww=s.wake_word;
      $('wwName').textContent=ww.name||'--';
      $('wwState').textContent=ww.running?'Listening':(ww.initialized?'Paused':'Standby (Not Init)');
      const infMs=(ww.inference_us/1000).toFixed(2);
      $('wwStats').textContent=`${ww.detections} hits / ${infMs} ms`;
      $('wwArena').textContent=ww.arena_total?`${(ww.arena_used/1024).toFixed(1)} / ${(ww.arena_total/1024).toFixed(1)} KB`:'--';
      const pPct=Math.min(100,Math.max(0,ww.prob*100));
      const pkPct=Math.min(100,Math.max(0,ww.peak*100));
      $('wwProbText').textContent=`${pPct.toFixed(1)}% / ${pkPct.toFixed(1)}%`;
      $('wwProbBar').style.width=`${pkPct.toFixed(1)}%`;
      $('wwProbBar').style.background=(ww.peak>=ww.cutoff)?'var(--ok)':'var(--accent)';
    }
    if(s.mcp){
      $('mcpUrl').textContent=`http://${s.system.ip}${s.mcp.endpoint}`;
      $('mcpTools').textContent=`${s.mcp.tool_count} tools`;
    }
    $('sysNet').textContent=`${s.system.ssid} (${s.system.ip})`;
    $('sysHeap').textContent=`${(s.system.heap_internal/1024).toFixed(0)}KB / ${(s.system.heap_psram/1024).toFixed(0)}KB`;
    $('sysUp').textContent=`${Math.floor(s.system.uptime_s/60)}m ${s.system.uptime_s%60}s`;

    // ESP-NOW
    if(s.espnow){
      const rc=s.espnow;
      $('bRc').textContent=rc.paired?`RC: ${rc.peer_name||'Paired'}`:'RC: Searching';
      $('bRc').className='badge '+(rc.paired?'ok':'');
      $('rcState').textContent=rc.paired?'PAIRED':(rc.enabled?'Searching (Broadcasting)':'Disabled');
      const tname=rc.tx_type===1?'1-Joystick':(rc.tx_type===2?'2-Joystick':'Unknown');
      $('rcPeer').textContent=rc.paired?`${rc.peer_name} (${tname})`:'--';
      $('rcMac').textContent=rc.paired?rc.peer_mac:'--';
      $('rcChan').textContent=`Wi-Fi Ch ${rc.wifi_channel}`;
      $('rcPkts').textContent=`${rc.rx_packets} / ${rc.tx_telemetry}`;
      $('rcAge').textContent=rc.paired?`${rc.age_ms} ms`:'--';
      renderRcBars(rc);
    }
  }catch(e){}
  finally{statusInFlight=false;}
}

function setPollRate(ms){
  pollMs=parseInt(ms);
  clearInterval(pollTimer);
  if(pollMs>0) pollTimer=setInterval(pollStatus,pollMs);
}

buildParamUIs();
drawJoy();
loadConfig();
pollStatus();
pollTimer=setInterval(pollStatus,pollMs);
</script>
</body>
</html>
)rawliteral";

#endif  // HOVER_WEB_UI_H
