using System.Diagnostics;
using System.Globalization;
using System.Text.Json;
using System.Text.RegularExpressions;
using Microsoft.Win32;
using System.Drawing.Drawing2D;
using Microsoft.Web.WebView2.WinForms;
using Microsoft.Web.WebView2.Core;

namespace SplitFrameStudio;

internal static class Program
{
    [STAThread] static void Main(string[] args)
    {
        ApplicationConfiguration.Initialize();
        using var mutex = new Mutex(true, @"Local\SplitFrameStudio", out bool first);
        if (!first) { MessageBox.Show("SplitFrame Studio is already running."); return; }
        Application.Run(new Studio(args.Contains("--tray")));
    }
}
public sealed class Profile
{
    public string Name {get;set;} = "New game";
    public string Exe {get;set;} = "";
    public string Source {get;set;} = "";
    public string FG {get;set;} = "";
    public int Quality {get;set;} = 0;
    public int Mult {get;set;} = 2;
    public int Pacing {get;set;} = 1;
    public int OutputHeight {get;set;}
    public int Enhance {get;set;}
    public int Cap {get;set;} = 60;
    public string Output {get;set;} = "";
    public bool Fullscreen {get;set;}
    public int TransferHeight {get;set;} = -1;
    public bool Overlay {get;set;}
    public bool Vsync {get;set;}
    public bool ExperimentalPresent {get;set;}
    public bool Hud {get;set;} = true;
    public int HudScale {get;set;} = 100;
    public int HudOpacity {get;set;} = 94;
    public int HudCorner {get;set;} = 1;
    public bool FastLegacy {get;set;}
    public bool Dedupe {get;set;}
    public bool DynamicUpload {get;set;}
    public bool BlockingPresent {get;set;}
    public bool SerialDelivery {get;set;}
    public bool FermiNative {get;set;}
    public bool FermiCache {get;set;}
    public bool BlendFallback {get;set;}
    public bool Auto {get;set;}
    public override string ToString() => Name;
}
public sealed class Preferences
{
    public List<Profile> Games {get;set;} = new();
    public int Selected {get;set;} = -1;
    public bool Auto {get;set;}
    public bool MinimizeToTray {get;set;} = true;
    public bool StartWithWindows {get;set;}
    public bool TelemetryUpload {get;set;}
    public bool AutoDisplayCheck {get;set;} = true;
}
internal sealed record Adapter(int Index,string Label,string Identity)
{
    public override string ToString()=>Label;
}
internal sealed record GameWindow(int Pid,long Handle,string Title,string Exe)
{
    public override string ToString()=>Title+" • "+Path.GetFileName(Exe);
}
internal sealed class Studio : Form
{
    static readonly Color Bg=Color.FromArgb(16,17,21), Side=Color.FromArgb(20,21,26),
        PanelColor=Color.FromArgb(25,27,34), Line=Color.FromArgb(43,45,55),
        TextColor=Color.FromArgb(244,244,248), Muted=Color.FromArgb(146,149,166),
        Accent=Color.FromArgb(161,138,255), Green=Color.FromArgb(91,213,172);
    readonly string root=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"SplitFrame");
    readonly string engine=Path.Combine(AppContext.BaseDirectory,"Mirage.exe");
    Preferences prefs=new();
    readonly List<Adapter> adapters=new();
    readonly Dictionary<int,List<string>> outputs=new();
    readonly List<GameWindow> windows=new();
    readonly List<string> csv=new();
    readonly Queue<float> captureHistory=new(), presentHistory=new();
    readonly Dictionary<string,Button> nav=new();
    readonly Panel page=new(){Dock=DockStyle.Fill,AutoScroll=true};
    readonly Label status=new(){AutoSize=true,ForeColor=Green};
    readonly Label crumb=new(){AutoSize=true};
    readonly System.Windows.Forms.Timer timer=new(){Interval=1500};
    readonly NotifyIcon tray=new();
    readonly TextBox log=new(){Multiline=true,ReadOnly=true,ScrollBars=ScrollBars.Vertical,Height=190,Dock=DockStyle.Top};
    readonly Label capture=new(), generated=new(), presented=new(), transfer=new(), pair=new(), dropped=new(), throughput=new(), gpuTime=new(), sourceSensors=new(), fgSensors=new();
    readonly Label activeGame=new();
    readonly Panel chart=new(){Height=150,Dock=DockStyle.Top};
    ListBox? games;
    ComboBox? sourceBox,fgBox,windowBox,qualityBox,outputBox;
    NumericUpDown? capBox;
    CheckBox? fullBox,autoProfile;
    TextBox? nameBox,exeBox,hardwareText;
    Button? startButton;
    Process? worker;
    string? sessionTrace;
    string displayVerification="Unavailable — run a 20-second display verification during gameplay.";
    bool verifying=false;
    double? verifiedDisplayedFps;
    string? verifiedDisplayAt;
    CancellationTokenSource? verificationCancel;
    WebView2? web;
    bool webReady=false;
    readonly JsonSerializerOptions jsonOptions=new(){PropertyNamingPolicy=JsonNamingPolicy.CamelCase};
    EventWaitHandle? stopEvent;
    Profile? runningProfile;
    long runningHandle;
    int launchGeneration;
    bool recoveryUsed;
    int targetPid=0,suppressedPid=0,activeSourceIndex=-1,activeFgIndex=-1;
    bool diagnostic=false, busy=false, loading=false, closing=false;
    string current="Dashboard",hardware="",lastMetric="No telemetry yet",memoryEvidence="",fermiEvidence="";
    Profile? manualProfile;
    TelemetrySession? activeTelemetry;
    bool uploading;
    string uploadStatus="Automatic uploads disabled";
    DateTimeOffset nextUpload=DateTimeOffset.MinValue;
    string TelemetryQueue=>Path.Combine(root,"telemetry-queue");
    readonly CancellationTokenSource uploadCancel=new();
    void SetupTelemetry(){
        // An explicit setup action opens an interactive local shell. GitHub CLI handles
        // OAuth/browser authorization; Studio never receives or stores a token.
        try{
            var info=new ProcessStartInfo("powershell.exe"){UseShellExecute=true};
            info.ArgumentList.Add("-NoExit");info.ArgumentList.Add("-Command");
            info.ArgumentList.Add("if (-not (Get-Command gh -ErrorAction SilentlyContinue)) { Write-Host 'Install GitHub CLI: winget install --id GitHub.cli -e ; then reopen Studio and run Setup again.'; return }; gh auth status --hostname github.com; if ($LASTEXITCODE -ne 0) { gh auth login --hostname github.com --web }; if ($LASTEXITCODE -ne 0) { return }; gh repo view SSTGxf/SplitFrame-Telemetry --json isPrivate; if ($LASTEXITCODE -ne 0) { gh repo create SSTGxf/SplitFrame-Telemetry --private --add-readme }; Write-Host 'Return to Studio and enable Automatic telemetry.'");
            Process.Start(info);
        }catch(Exception){Append("Setup unavailable. Install GitHub CLI and run gh auth login; create SSTGxf/SplitFrame-Telemetry as private with a README.");}
    }
    void FinishTelemetry(int? exitCode,string reason){
        var session=activeTelemetry;activeTelemetry=null;if(session==null)return;
        try{
            var saved=session.Finish(TelemetryQueue,exitCode,reason);
            if(saved!=null){uploadStatus="Session saved locally; pending upload";nextUpload=DateTimeOffset.MinValue;Append(uploadStatus);}
        }catch(Exception){uploadStatus="Telemetry packaging failed; original CSVs retained in Evidence folder";Append(uploadStatus);}
        if(!closing)_=TryUpload();
    }
    async Task TryUpload(){
        if(closing||uploading||worker!=null||!prefs.TelemetryUpload||DateTimeOffset.UtcNow<nextUpload)return;
        uploading=true;nextUpload=DateTimeOffset.UtcNow.AddSeconds(60);
        try{
            if(TelemetryUpload.Pending(TelemetryQueue).Length==0){if(uploadStatus=="Automatic uploads disabled")uploadStatus="Ready — finish a session";return;}
            uploadStatus="Uploading session…";PushWeb(true);
            uploadStatus=await TelemetryUpload.Send(TelemetryQueue,uploadCancel.Token);
            Append(uploadStatus);
        }catch(OperationCanceledException){uploadStatus="Upload interrupted; local evidence retained";}
        catch(Exception){uploadStatus="Upload pending — check GitHub CLI login and network";Append(uploadStatus);}
        finally{uploading=false;if(!closing)PushWeb(true);}
    }
    void ToggleTelemetry(bool enable){
        prefs.TelemetryUpload=enable;SavePrefs();
        uploadStatus=enable?"Ready — pending sessions will upload":"Automatic uploads disabled";
        nextUpload=DateTimeOffset.MinValue;if(enable)_=TryUpload();
    }
    DateTimeOffset? lastMetricAt;
    Profile? Selected=>prefs.Selected>=0&&prefs.Selected<prefs.Games.Count?prefs.Games[prefs.Selected]:null;

    public Studio(bool startTray)
    {
        Text="SplitFrame Studio • Mirage v0.5.3";
        Size=new Size(1180,790); MinimumSize=new Size(900,650); StartPosition=FormStartPosition.CenterScreen;
        BackColor=Bg;ForeColor=TextColor;Font=new Font("Segoe UI",10);
        Directory.CreateDirectory(root);LoadPrefs();if(prefs.TelemetryUpload)uploadStatus="Ready — finish a session";
        var sidebar=new Panel{Dock=DockStyle.Left,Width=228,BackColor=Side,Padding=new Padding(16,24,16,16)};
        var brand=Label("◈  SplitFrame\n      S T U D I O",17,Accent);brand.Dock=DockStyle.Top;brand.Height=77;
        var navStack=new FlowLayoutPanel{Dock=DockStyle.Fill,FlowDirection=FlowDirection.TopDown,WrapContents=false,AutoScroll=true};
        foreach(var title in new[]{"Dashboard","Games","Frame Generation","Hardware","Settings"}){
            var b=Button(title,false);b.Width=190;b.Height=44;b.TextAlign=ContentAlignment.MiddleLeft;
            b.Click+=(_,_)=>ShowPage(title);nav.Add(title,b);navStack.Controls.Add(b);
        }
        var footer=Label("●  MIRAGE 0.4 / EXPERIMENTAL",9,Muted);footer.Dock=DockStyle.Bottom;footer.Height=40;
        sidebar.Controls.Add(navStack);sidebar.Controls.Add(brand);sidebar.Controls.Add(footer);
        var main=new Panel{Dock=DockStyle.Fill};
        var top=new Panel{Dock=DockStyle.Top,Height=62,BackColor=Side,Padding=new Padding(24,18,24,10)};
        crumb.Text="STUDIO  /  Dashboard";crumb.Dock=DockStyle.Left;crumb.ForeColor=Muted;
        status.Text="●  IDLE";status.Dock=DockStyle.Right;top.Controls.Add(crumb);top.Controls.Add(status);
        main.Controls.Add(page);main.Controls.Add(top);Controls.Add(main);Controls.Add(sidebar);
        log.BackColor=PanelColor;log.ForeColor=Muted;log.BorderStyle=BorderStyle.FixedSingle;
        chart.BackColor=PanelColor;chart.Paint+=DrawChart;
        var menu=new ContextMenuStrip();menu.Items.Add("Open Studio",null,(_,_)=>Restore());menu.Items.Add("Stop Mirage",null,(_,_)=>Stop(true));menu.Items.Add("Exit",null,(_,_)=>Close());
        tray.Icon=SystemIcons.Application;tray.Text="SplitFrame Studio";tray.ContextMenuStrip=menu;tray.DoubleClick+=(_,_)=>Restore();tray.Visible=true;
        Resize+=(_,_)=>{if(WindowState==FormWindowState.Minimized&&prefs.MinimizeToTray)Hide();};
        FormClosing+=(_,_)=>{closing=true;timer.Stop();uploadCancel.Cancel();Stop(false);SavePrefs();tray.Visible=false;tray.Dispose();};
        timer.Tick+=(_,_)=>Tick();
        Shown+=async (_,_)=>{ShowPage("Dashboard");await RefreshHardware();RefreshWindows();await InitWeb();timer.Start();if(startTray){WindowState=FormWindowState.Minimized;Hide();}};
    }
    const string StudioUri="https://splitframe.local/index.html";
    int webRecoveryAttempts=0;
    bool webRecovering=false;
    readonly string webSession=Guid.NewGuid().ToString("N");
    void RecordUiFailure(string reason)
    {
        try{File.AppendAllText(Path.Combine(root,"ui-startup.log"),DateTime.Now.ToString("O")+" "+reason+Environment.NewLine);}catch{}
        Append(reason);
    }
    void NativeFallback(string reason)
    {
        RecordUiFailure(reason);webReady=false;
        if(web!=null){Controls.Remove(web);web.Dispose();web=null;}
        foreach(Control c in Controls)c.Show();
        ShowPage("Dashboard");
        MessageBox.Show(this,reason+"\nThe basic recovery interface is available. Details: "+Path.Combine(root,"ui-startup.log"),
            "SplitFrame UI recovery",MessageBoxButtons.OK,MessageBoxIcon.Warning);
    }
    async Task RecoverWeb(WebView2 failed,string reason)
    {
        if(closing||webRecovering||web!=failed)return;
        webRecovering=true;webReady=false;
        RecordUiFailure(reason);
        try{
            if(webRecoveryAttempts>=2){NativeFallback("WebView2 repeatedly exited. "+reason);return;}
            ++webRecoveryAttempts;
            Controls.Remove(failed);failed.Dispose();web=null;
            foreach(Control c in Controls)c.Show();
            ShowPage("Dashboard");
            await Task.Delay(750);
            if(!closing)await InitWeb();
        }finally{webRecovering=false;}
    }
    async Task InitWeb()
    {
        try{
            // The legacy display adapter can be incompatible with Chromium GPU composition.
            // This disables GPU acceleration only for Studio's browser process, not Mirage.
            var options=new CoreWebView2EnvironmentOptions("--disable-gpu");
            string profile=Path.Combine(root,"WebView-v032",webSession+"-"+webRecoveryAttempts);
            var env=await CoreWebView2Environment.CreateAsync(null,profile,options);
            RecordUiFailure("WebView2 runtime "+env.BrowserVersionString+"; attempt "+webRecoveryAttempts+"; profile "+profile);
            env.BrowserProcessExited+=(_,e)=>{
                if(!closing&&IsHandleCreated)try{BeginInvoke(new Action(()=>RecordUiFailure("Browser process exit: "+e.BrowserProcessExitKind+" PID "+e.BrowserProcessId)));}catch(InvalidOperationException){}
            };
            web=new WebView2{Dock=DockStyle.Fill,DefaultBackgroundColor=Bg};
            Controls.Add(web);web.BringToFront();
            await web.EnsureCoreWebView2Async(env);
            var currentWeb=web;
            var core=currentWeb.CoreWebView2;
            core.Settings.AreDevToolsEnabled=false;core.Settings.AreDefaultContextMenusEnabled=false;
            core.Settings.AreHostObjectsAllowed=false;core.Settings.IsStatusBarEnabled=false;
            // Use a stable local origin instead of NavigateToString/about:blank filtering.
            string assets=Path.Combine(root,"Studio-v031");
            Directory.CreateDirectory(assets);
            using(var stream=typeof(Studio).Assembly.GetManifestResourceStream("SplitFrameStudio.Studio.html")??throw new InvalidOperationException("Missing approved UI resource."))
            using(var output=File.Create(Path.Combine(assets,"index.html")))stream.CopyTo(output);
            core.SetVirtualHostNameToFolderMapping("splitframe.local",assets,CoreWebView2HostResourceAccessKind.Deny);
            var handshake=new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            core.NavigationStarting+=(_,e)=>{if(e.Uri!=StudioUri)e.Cancel=true;};
            core.NewWindowRequested+=(_,e)=>e.Handled=true;
            core.NavigationCompleted+=(_,e)=>{if(!e.IsSuccess)handshake.TrySetException(new InvalidOperationException("Local UI navigation failed: "+e.WebErrorStatus));};
            core.ProcessFailed+=(_,e)=>{
                string msg="WebView2 process failed: "+e.ProcessFailedKind+" reason="+e.Reason+" exit=0x"+unchecked((uint)e.ExitCode).ToString("X8")+" description="+e.ProcessDescription;
                if(closing||web!=currentWeb)return;
                RecordUiFailure(msg);
                // GPU and utility subprocess exits are normally self-recovering.
                if(e.ProcessFailedKind!=CoreWebView2ProcessFailedKind.BrowserProcessExited &&
                   e.ProcessFailedKind!=CoreWebView2ProcessFailedKind.RenderProcessExited)return;
                if(!handshake.Task.IsCompleted){handshake.TrySetException(new InvalidOperationException(msg));return;}
                if(IsHandleCreated)BeginInvoke(new Action(async ()=>{await RecoverWeb(currentWeb,msg);}));
            };
            core.WebMessageReceived+=async (_,e)=>{
                if(web!=currentWeb||!string.Equals(e.Source,StudioUri,StringComparison.OrdinalIgnoreCase))return;
                try{
                    using var j=JsonDocument.Parse(e.WebMessageAsJson);
                    string? action=j.RootElement.GetProperty("action").GetString();
                    if(action=="uiError"){handshake.TrySetException(new InvalidOperationException(j.RootElement.GetProperty("message").GetString()));return;}
                    await WebAction(j.RootElement);
                    if(action=="ready")handshake.TrySetResult(true);
                    PushWeb(true);
                }catch(Exception ex){if(!handshake.Task.IsCompleted)handshake.TrySetException(ex);else WebToast(ex.Message);}
            };
            core.Navigate(StudioUri);
            await handshake.Task.WaitAsync(TimeSpan.FromSeconds(12));
            // Do not hide the native controls until the approved UI has rendered and sent ready.
            foreach(Control c in Controls)if(c!=web)c.Hide();
            sourceBox=fgBox=windowBox=qualityBox=outputBox=null;games=null;nameBox=exeBox=hardwareText=null;capBox=null;fullBox=autoProfile=null;startButton=null;
            web.BringToFront();
            RecordUiFailure("Approved HTML UI ready; WebView2 software composition enabled.");
        }catch(Exception e){
            string reason="Approved HTML UI could not start: "+e.Message;
            if(!closing&&web!=null&&!webRecovering&&webRecoveryAttempts<2)await RecoverWeb(web,reason);
            else if(!closing)NativeFallback(reason);
        }
    }
    void WebToast(string message)
    {
        if(webReady&&web?.CoreWebView2!=null&&!closing)
            try{web.CoreWebView2.PostWebMessageAsJson(JsonSerializer.Serialize(new{type="toast",text=message},jsonOptions));}catch(InvalidOperationException){}catch(System.Runtime.InteropServices.COMException){}
        Append(message);
    }
    void PushWeb(bool force=false)
    {
        if(!webReady||web?.CoreWebView2==null||closing)return;
        var p=Selected??new Profile();
        int si=FindAdapter(p.Source,"vendor=0x1002"),fi=FindAdapter(p.FG,"vendor=0x10de");
        int Index(int n)=>n>=0&&n<adapters.Count?adapters[n].Index:-1;
        double[] metrics=Array.Empty<double>();
        if(lastMetricAt.HasValue){
            var parts=lastMetric.Split(',');if(parts.Length==26&&parts.All(x=>double.TryParse(x,NumberStyles.Float,CultureInfo.InvariantCulture,out _)))
                metrics=parts.Select(x=>double.Parse(x,CultureInfo.InvariantCulture)).ToArray();
        }
        var payload=new{type="state",force,state=new{
            games=prefs.Games,selected=prefs.Selected,adapters=adapters.Select(a=>new{a.Index,a.Label,a.Identity,outputs=outputs.GetValueOrDefault(a.Index)??new List<string>()}),
            windows,displayVerification,verifying,verifiedDisplayedFps,verifiedDisplayAt,metric=metrics,captureHistory=captureHistory.ToArray(),presentHistory=presentHistory.ToArray(),hardware,log=log.Text,memoryEvidence,fermiEvidence,
            running=worker!=null,diagnostic,activeGame=worker!=null&&!diagnostic?manualProfile?.Name:null,
            lastSessionGame=manualProfile?.Name,lastSessionQuality=manualProfile?.Quality,lastSampleAt=lastMetricAt?.ToLocalTime().ToString("HH:mm:ss"),
            telemetryFrozen=metrics.Length>0&&(worker==null||diagnostic),
            auto=prefs.Auto,startup=prefs.StartWithWindows,minimize=prefs.MinimizeToTray,
            autoDisplayCheck=prefs.AutoDisplayCheck,telemetryUpload=prefs.TelemetryUpload,uploadStatus,uploading,
            sourceIndex=Index(si),fgIndex=Index(fi),activeSourceIndex,activeFgIndex
        }};
        try{web.CoreWebView2.PostWebMessageAsJson(JsonSerializer.Serialize(payload,jsonOptions));}catch(InvalidOperationException){}catch(System.Runtime.InteropServices.COMException){}
    }
    async Task WebAction(JsonElement j)
    {
        string Str(string k)=>j.TryGetProperty(k,out var v)?v.GetString()??"":"";
        int Num(string k,int def=-1)=>j.TryGetProperty(k,out var v)&&v.TryGetInt32(out int n)?n:def;
        switch(Str("action")){
            case "ready":webReady=true;break;
            case "browse":
                using(var d=new OpenFileDialog{Filter="Windows executable|*.exe"})if(d.ShowDialog()==DialogResult.OK)
                    web!.CoreWebView2.PostWebMessageAsJson(JsonSerializer.Serialize(new{type="browse",path=d.FileName},jsonOptions));
                break;
            case "saveGame":{
                string exe=Str("exe"),name=Str("name");int i=Num("index");
                if(!File.Exists(exe)||!exe.EndsWith(".exe",StringComparison.OrdinalIgnoreCase)||string.IsNullOrWhiteSpace(name)){WebToast("Choose an existing executable and game name.");break;}
                if(i>=0&&i<prefs.Games.Count){var p=prefs.Games[i];p.Name=name;p.Exe=exe;p.Quality=Math.Clamp(Num("quality",0),0,2);}
                else{prefs.Games.Add(new Profile{Name=name,Exe=exe,Quality=Math.Clamp(Num("quality",0),0,2)});i=prefs.Games.Count-1;}
                prefs.Selected=i;SavePrefs();break;
            }
            case "select":{int i=Num("index");if(i>=0&&i<prefs.Games.Count){prefs.Selected=i;SavePrefs();}break;}
            case "remove":{int i=Num("index");if(worker==null&&i>=0&&i<prefs.Games.Count){prefs.Games.RemoveAt(i);prefs.Selected=Math.Min(prefs.Selected,prefs.Games.Count-1);SavePrefs();}break;}
            case "useWindow":{
                if(!j.TryGetProperty("handle",out var h)||!h.TryGetInt64(out long handle))break;
                var w=windows.FirstOrDefault(x=>x.Handle==handle);if(w==null)break;
                int i=prefs.Games.FindIndex(x=>string.Equals(x.Exe,w.Exe,StringComparison.OrdinalIgnoreCase));
                if(i<0){prefs.Games.Add(new Profile{Name=w.Title,Exe=w.Exe});i=prefs.Games.Count-1;}
                prefs.Selected=i;SavePrefs();break;
            }
            case "refreshWindows":RefreshWindows();break;
            case "refreshHardware":await RefreshHardware();break;
            case "start":{
                if(worker!=null)break;
                RefreshWindows();var p=Selected;
                if(p==null){WebToast("Add a game profile first.");break;}
                var w=windows.FirstOrDefault(x=>string.Equals(x.Exe,p.Exe,StringComparison.OrdinalIgnoreCase));
                if(w==null){WebToast("Start the game in borderless or windowed mode first.");break;}
                StartGame(p,w);break;
            }
            case "stop":Stop(true);break;
            case "launch":Launch();break;
            case "test":StartDiagnostic(false,1280,720);break;
            case "bench":{int h=Num("height",720);if(h==720||h==1080)StartDiagnostic(true,h*16/9,h);break;}
            case "compare":{
                if(worker!=null){WebToast("Stop the current session first.");break;}
                var p=Selected??new Profile();if(Pair(p,out int s,out int f))
                    Run(new List<string>{"--compare","--source",s.ToString(),"--fg",f.ToString(),"--width","1280","--height","720"},true);
                break;
            }
            case "export":Export();break;
            case "evidenceFolder":
                try{
                    var dir=sessionTrace is null?Path.Combine(root,"verification"):Path.GetDirectoryName(sessionTrace)!;
                    Directory.CreateDirectory(dir);Process.Start(new ProcessStartInfo(dir){UseShellExecute=true});
                }catch(Exception e){WebToast("Evidence folder unavailable: "+e.Message);}
                break;
            case "verifyDisplay":await VerifyDisplay();break;
            case "telemetrySetup":SetupTelemetry();break;
            case "telemetryRetry":nextUpload=DateTimeOffset.MinValue;await TryUpload();break;
            case "folder":Process.Start(new ProcessStartInfo(root){UseShellExecute=true});break;
            case "swap":{
                var p=Selected;if(p==null)break;
                int si=FindAdapter(p.Source,"vendor=0x1002"),fi=FindAdapter(p.FG,"vendor=0x10de");
                if(si>=0&&fi>=0&&si!=fi){p.Source=adapters[fi].Identity;p.FG=adapters[si].Identity;p.Output="";SavePrefs();}else WebToast("Select two available GPUs first.");break;
            }
            case "config":{
                string key=Str("key"),v=Str("value");var p=Selected;
                bool on=v=="true";int.TryParse(v,out int n);
                switch(key){
                    case "auto":prefs.Auto=on;break;
                    case "autoDisplayCheck":prefs.AutoDisplayCheck=on;break;
                    case "telemetryUpload":ToggleTelemetry(on);break;
                    case "minimize":prefs.MinimizeToTray=on;break;
                    case "startup":
                        using(var reg=Registry.CurrentUser.CreateSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run")){
                            if(on)reg.SetValue("SplitFrameStudio","\""+Application.ExecutablePath+"\" --tray");else reg.DeleteValue("SplitFrameStudio",false);
                        }prefs.StartWithWindows=on;break;
                    default:
                        if(p==null){WebToast("Add a profile first.");break;}
                        switch(key){
                            case "source":if(v==""||adapters.Any(a=>a.Identity==v))p.Source=v;break;
                            case "fg":if(v==""||adapters.Any(a=>a.Identity==v)){p.FG=v;p.Output="";}break;
                            case "quality":p.Quality=Math.Clamp(n,0,2);break;
                            case "pacing":p.Pacing=Math.Clamp(n,0,2);break;
                            case "mult":p.Mult=Math.Clamp(n,0,4);break;
                            case "outputHeight":if(n==0||n==720||n==1080)p.OutputHeight=n;break;
                            case "enhance":p.Enhance=Math.Clamp(n,0,2);break;
                            case "cap":p.Cap=Math.Clamp(n,10,60);break;
                            case "transferHeight":if(n==-2||n==-1||n==0||n==360||n==540||n==720||n==1080)p.TransferHeight=n;break;
                            case "mode":p.Fullscreen=n==1;p.Overlay=n==2;break;
                            case "output":p.Output=v;break;
                            case "vsync":p.Vsync=on;break;
                            case "experimentalPresent":p.ExperimentalPresent=on;break;
                            case "hud":p.Hud=on;break;
                            case "hudScale":p.HudScale=Math.Clamp(n,50,150);break;
                            case "hudOpacity":p.HudOpacity=Math.Clamp(n,35,100);break;
                            case "hudCorner":p.HudCorner=Math.Clamp(n,0,3);break;
                            case "fastLegacy":p.FastLegacy=on;break;
                            case "dedupe":p.Dedupe=on;break;
                            case "dynamicUpload":p.DynamicUpload=on;break;
                            case "blockingPresent":p.BlockingPresent=on;break;
                            case "serialDelivery":p.SerialDelivery=on;if(on)p.FermiNative=false;break;
                            case "fermiNative":p.FermiNative=on;if(on)p.SerialDelivery=false;break;
                            case "fermiCache":p.FermiCache=on;break;
                            case "blendFallback":p.BlendFallback=on;break;
                            case "profileAuto":p.Auto=on;break;
                        }break;
                }SavePrefs();break;
            }
        }
    }
    void LoadPrefs()
    {
        try{var path=Path.Combine(root,"profiles.json");if(File.Exists(path))prefs=JsonSerializer.Deserialize<Preferences>(File.ReadAllText(path))??new();if(prefs.Selected>=prefs.Games.Count||prefs.Selected< -1)prefs.Selected=-1;}
        catch(Exception e){MessageBox.Show("Could not load profiles: "+e.Message);}
    }
    void SavePrefs()
    {
        try{var path=Path.Combine(root,"profiles.json");File.WriteAllText(path+".tmp",JsonSerializer.Serialize(prefs,new JsonSerializerOptions{WriteIndented=true}));File.Move(path+".tmp",path,true);}
        catch(Exception e){Append("Settings save failed: "+e.Message);}
    }
    static Label Label(string text,int size=10,Color? color=null)=>new(){Text=text,AutoSize=true,ForeColor=color??TextColor,Font=new Font("Segoe UI",size)};
    static Button Button(string text,bool primary=true)
    {
        var b=new Button{Text=text,AutoSize=true,MinimumSize=new Size(100,36),FlatStyle=FlatStyle.Flat,
            BackColor=primary?Accent:PanelColor,ForeColor=primary?Bg:TextColor,Margin=new Padding(3,4,8,4)};
        b.FlatAppearance.BorderColor=primary?Accent:Line;return b;
    }
    static ComboBox Combo()=>new(){DropDownStyle=ComboBoxStyle.DropDownList,BackColor=PanelColor,ForeColor=TextColor,Width=370};
    static TextBox Input()=>new(){BackColor=PanelColor,ForeColor=TextColor,Width=370,BorderStyle=BorderStyle.FixedSingle};
    static CheckBox Check(string text,bool value)=>new(){Text=text,Checked=value,AutoSize=true,ForeColor=TextColor,Margin=new Padding(3,8,3,8)};
    static FlowLayoutPanel Row(params Control[] controls)
    {
        var p=new FlowLayoutPanel{AutoSize=true,AutoSizeMode=AutoSizeMode.GrowAndShrink,WrapContents=true,Dock=DockStyle.Top,Padding=new Padding(0,3,0,3)};
        p.Controls.AddRange(controls);return p;
    }
    static Panel Card(string title,params Control[] controls)
    {
        var p=new Panel{Dock=DockStyle.Top,AutoSize=true,AutoSizeMode=AutoSizeMode.GrowAndShrink,BackColor=PanelColor,Padding=new Padding(18,12,18,14),Margin=new Padding(0,0,0,12)};
        for(int i=controls.Length-1;i>=0;i--){controls[i].Dock=DockStyle.Top;p.Controls.Add(controls[i]);}
        var header=Label(title,13,Accent);header.Dock=DockStyle.Top;header.Padding=new Padding(0,0,0,10);p.Controls.Add(header);
        return p;
    }
    static void Add(Panel host,Control c){c.Dock=DockStyle.Top;host.Controls.Add(c);c.BringToFront();}
    void ShowPage(string title)
    {
        current=title;crumb.Text="STUDIO  /  "+title;
        foreach(var kv in nav){kv.Value.BackColor=kv.Key==title?Color.FromArgb(39,34,56):Side;kv.Value.ForeColor=kv.Key==title?Accent:Muted;}
        page.SuspendLayout();page.Controls.Clear();page.Padding=new Padding(26);
        sourceBox=fgBox=windowBox=qualityBox=outputBox=null;games=null;nameBox=exeBox=hardwareText=null;capBox=null;fullBox=autoProfile=null;startButton=null;
        Add(page,Label(title,24));Add(page,Label(title switch{"Dashboard"=>"External frame generation • live engine metrics","Games"=>"Manage executable profiles and select running windows","Frame Generation"=>"Assign GPU roles and tune Mirage","Hardware"=>"Enumerate hardware and run real compatibility tests",_=>"Application preferences and automation"},10,Muted));
        switch(title){case "Dashboard":Dashboard();break;case "Games":Games();break;case "Frame Generation":FrameGeneration();break;case "Hardware":Hardware();break;default:Settings();break;}
        page.ResumeLayout();RefreshStatus();
    }
    void Dashboard()
    {
        activeGame.Text="No active capture";activeGame.AutoSize=true;
        startButton=Button("Start frame generation");startButton.Click+=(_,_)=>{if(worker!=null)Stop(true);else StartSelected();};
        var quick=Button("Select game",false);quick.Click+=(_,_)=>ShowPage("Games");
        Add(page,Card("MIRAGE • 2× interpolation",activeGame,Row(startButton,quick)));
        foreach(var l in new[]{capture,generated,presented,transfer,pair,dropped,throughput,gpuTime,sourceSensors,fgSensors}){l.AutoSize=true;l.Font=new Font("Segoe UI",12);l.ForeColor=TextColor;}
        Add(page,Card("LIVE ENGINE TELEMETRY",Row(capture,generated,presented),Row(transfer,pair,dropped,throughput,gpuTime),Row(sourceSensors,fgSensors),chart,Label("Purple: unique captures/s   •   Green: successful Present calls/s (not scanout FPS)",9,Muted)));
        var export=Button("Export session CSV",false);export.Click+=(_,_)=>Export();
        var verify=Button("Verify displayed FPS (20s)",false);verify.Click+=async(_,_)=>await VerifyDisplay();
        Add(page,Card("DIAGNOSTICS",Label("Capture and presentation counts are not game-native FPS. GPU vendor sensors and local process VRAM budget utilization appear when supported; no measured scanout rate.",9,Muted),log,Row(export,verify)));
        UpdateMetrics(null);
    }
    void Games()
    {
        games=new ListBox{Height=125,BackColor=Bg,ForeColor=TextColor,BorderStyle=BorderStyle.FixedSingle};
        foreach(var p in prefs.Games)games.Items.Add(p);games.SelectedIndex=prefs.Selected;
        games.SelectedIndexChanged+=(_,_)=>{if(loading)return;CommitProfile();prefs.Selected=games.SelectedIndex;SavePrefs();LoadProfile();};
        var add=Button("Add executable");add.Click+=(_,_)=>AddGame();
        var remove=Button("Remove profile",false);remove.Click+=(_,_)=>{if(Selected is null||worker!=null)return;prefs.Games.RemoveAt(prefs.Selected);prefs.Selected=prefs.Games.Count-1;SavePrefs();ShowPage("Games");};
        var launch=Button("Launch game",false);launch.Click+=(_,_)=>Launch();
        Add(page,Card("GAME LIBRARY",games,Row(add,remove,launch)));
        nameBox=Input();exeBox=Input();exeBox.ReadOnly=true;
        var browse=Button("Browse",false);browse.Click+=(_,_)=>{if(Selected is null)return;using var d=new OpenFileDialog{Filter="Windows executable|*.exe"};if(d.ShowDialog()==DialogResult.OK){exeBox.Text=d.FileName;CommitProfile();}};
        windowBox=Combo();var refresh=Button("Refresh windows",false);refresh.Click+=(_,_)=>RefreshWindows();
        var use=Button("Use selected window",false);use.Click+=(_,_)=>UseWindow();
        autoProfile=Check("Auto-activate this profile",false);
        var save=Button("Save profile");save.Click+=(_,_)=>{CommitProfile();ShowPage("Games");};
        var start=Button("Start selected game",false);start.Click+=(_,_)=>StartSelected();
        Add(page,Card("PROFILE",Label("Display name"),Row(nameBox),Label("Executable (exact path)"),Row(exeBox,browse),autoProfile,Row(save,start)));
        Add(page,Card("RUNNING WINDOWS",Row(windowBox,refresh,use),Label("Select a running game to create or start an executable profile. Games are not injected or modified.",9,Muted)));
        LoadProfile();RefreshWindows();
    }
    void FrameGeneration()
    {
        sourceBox=Combo();fgBox=Combo();outputBox=Combo();fgBox.SelectedIndexChanged+=(_,_)=>LoadOutputs();
        var swap=Button("Swap GPU roles",false);swap.Click+=(_,_)=>{int i=sourceBox.SelectedIndex;sourceBox.SelectedIndex=fgBox.SelectedIndex;fgBox.SelectedIndex=i;};
        qualityBox=Combo();qualityBox.Items.AddRange(new object[]{"Performance • 32px motion blocks, ±8","Balanced • adaptive 16/32px, ±12","Quality • ±16 / step 2"});
        capBox=new NumericUpDown{Minimum=10,Maximum=60,Value=60,Width=100,BackColor=PanelColor,ForeColor=TextColor};
        fullBox=Check("Fullscreen on separate FG-connected display",false);
        var save=Button("Save configuration");save.Click+=(_,_)=>{CommitProfile();Append("Configuration saved. Restart capture to apply.");};
        Add(page,Card("GPU ASSIGNMENT",Label("Capture / source adapter"),Row(sourceBox),Label("Interpolation adapter"),Row(fgBox),Row(swap),Label("Selected capture adapter is not proof of actual game render adapter.",9,Muted)));
        Add(page,Card("INTERPOLATION",Label("Multiplier and post-processing: configure in Studio web interface"),Label("Motion search preset"),Row(qualityBox),Label("Maximum unique capture sampling FPS (source-driven)"),Row(capBox),Label("FG output display"),Row(outputBox),fullBox,Label("Native output resolution; motion-map resolution varies by preset. Same-monitor full-screen is intentionally not enabled in Studio.",9,Muted),Row(save)));
        LoadProfile();
    }
    void Hardware()
    {
        hardwareText=new TextBox{Multiline=true,ReadOnly=true,ScrollBars=ScrollBars.Vertical,Height=200,BackColor=Bg,ForeColor=TextColor,Text=hardware};
        var refresh=Button("Refresh adapters",false);refresh.Click+=async (_,_)=>await RefreshHardware();
        var test=Button("GPU compatibility test");test.Click+=(_,_)=>StartDiagnostic(false,1280,720);
        var b720=Button("Benchmark 720p",false);b720.Click+=(_,_)=>StartDiagnostic(true,1280,720);
        var b1080=Button("Benchmark 1080p",false);b1080.Click+=(_,_)=>StartDiagnostic(true,1920,1080);
        Add(page,Card("DETECTED ADAPTERS",hardwareText,Row(refresh),Label("PCIe PnP snapshot is shown where supported (may idle down). GPU temperature and utilization are optional vendor-driver readings; unsupported sensors are blank. Verify loaded link with GPU-Z.",9,Muted)));
        Add(page,Card("VALIDATION • selected profile GPU pair",Row(test,b720,b1080),Label("Benchmark reports blocking transfer CPU wall time and synchronized generation + readback; not PCIe link speed or game performance.",9,Muted),log));
    }
    void Settings()
    {
        var automatic=Check("Automatically start for opted-in running game profiles",prefs.Auto);
        var minimize=Check("Minimize to notification area",prefs.MinimizeToTray);
        var startup=Check("Start Studio with Windows (notification area)",prefs.StartWithWindows);
        automatic.CheckedChanged+=(_,_)=>{prefs.Auto=automatic.Checked;SavePrefs();};
        minimize.CheckedChanged+=(_,_)=>{prefs.MinimizeToTray=minimize.Checked;SavePrefs();};
        startup.CheckedChanged+=(_,_)=>{
            try{
                using var key=Registry.CurrentUser.CreateSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run");
                if(startup.Checked)key.SetValue("SplitFrameStudio","\""+Application.ExecutablePath+"\" --tray");
                else key.DeleteValue("SplitFrameStudio",false);
                prefs.StartWithWindows=startup.Checked;SavePrefs();
            }catch(Exception e){Append(e.Message);}
        };
        var telemetry=Check("Automatically upload completed session evidence to private GitHub repository",prefs.TelemetryUpload);
        telemetry.CheckedChanged+=(_,_)=>ToggleTelemetry(telemetry.Checked);
        var setup=Button("Set up GitHub",false);setup.Click+=(_,_)=>SetupTelemetry();
        var retry=Button("Retry pending",false);retry.Click+=async (_,_)=>{nextUpload=DateTimeOffset.MinValue;await TryUpload();};
        Add(page,Card("SESSION TELEMETRY",telemetry,Label("Opt-in: numeric evidence, selected engine diagnostics and game executable name. No screenshots or full file paths. Local backup retained.",9,Muted),Row(setup,retry)));
        var open=Button("Open settings folder",false);open.Click+=(_,_)=>Process.Start(new ProcessStartInfo(root){UseShellExecute=true});
        Add(page,Card("AUTOMATION",automatic,minimize,startup,Label("F12 stops the engine preview. Stopping manually suppresses auto-restart until the target game exits. Exit Studio to stop its engine.",9,Muted),Row(open)));
        Add(page,Card("ABOUT",Label("SplitFrame Studio 0.2 • Mirage / Direct3D 11",13),Label("Portable Windows application. No network or game integration required. Hardware validation pending.",9,Muted)));
    }
    void LoadProfile()
    {
        loading=true;
        var p=Selected;
        if(nameBox!=null)nameBox.Text=p?.Name??"";
        if(exeBox!=null)exeBox.Text=p?.Exe??"";
        if(autoProfile!=null)autoProfile.Checked=p?.Auto??false;
        if(sourceBox!=null&&fgBox!=null){
            sourceBox.Items.Clear();fgBox.Items.Clear();
            foreach(var a in adapters){sourceBox.Items.Add(a);fgBox.Items.Add(a);}
            sourceBox.SelectedIndex=FindAdapter(p?.Source,"vendor=0x1002");
            fgBox.SelectedIndex=FindAdapter(p?.FG,"vendor=0x10de");LoadOutputs();
        }
        if(qualityBox!=null)qualityBox.SelectedIndex=Math.Clamp(p?.Quality??0,0,2);
        if(capBox!=null)capBox.Value=Math.Clamp(p?.Cap??60,10,60);
        if(fullBox!=null)fullBox.Checked=p?.Fullscreen??false;
        loading=false;
    }
    void LoadOutputs(){
        if(outputBox==null)return;outputBox.Items.Clear();outputBox.Items.Add("Automatic / separate display preferred");
        if(fgBox?.SelectedItem is Adapter a&&outputs.TryGetValue(a.Index,out var list))foreach(var o in list)outputBox.Items.Add(o);
        int i=outputBox.Items.IndexOf(Selected?.Output??"");outputBox.SelectedIndex=i>=0?i:0;
    }
    int FindAdapter(string? identity,string vendor)
    {
        if(!string.IsNullOrEmpty(identity)){var hits=adapters.Select((a,i)=>(a,i)).Where(x=>x.a.Identity==identity).ToList();return hits.Count==1?hits[0].i:-1;}
        var matches=adapters.Select((a,i)=>(a,i)).Where(x=>x.a.Identity.Contains(vendor,StringComparison.OrdinalIgnoreCase)).ToList();
        return matches.Count==1?matches[0].i:-1;
    }
    void CommitProfile()
    {
        if(loading||Selected is not Profile p)return;
        if(nameBox!=null&&!string.IsNullOrWhiteSpace(nameBox.Text))p.Name=nameBox.Text.Trim();
        if(exeBox!=null)p.Exe=exeBox.Text;
        if(autoProfile!=null)p.Auto=autoProfile.Checked;
        if(sourceBox?.SelectedItem is Adapter a)p.Source=a.Identity;
        if(fgBox?.SelectedItem is Adapter b)p.FG=b.Identity;
        if(qualityBox!=null&&qualityBox.SelectedIndex>=0)p.Quality=qualityBox.SelectedIndex;
        if(capBox!=null)p.Cap=(int)capBox.Value;
        if(fullBox!=null)p.Fullscreen=fullBox.Checked;
        if(outputBox!=null)p.Output=outputBox.SelectedIndex>0?outputBox.SelectedItem?.ToString()??"":"";
        SavePrefs();
    }
    void AddGame()
    {
        using var d=new OpenFileDialog{Filter="Windows executable|*.exe"};
        if(d.ShowDialog()!=DialogResult.OK)return;
        AddProfile(d.FileName,Path.GetFileNameWithoutExtension(d.FileName));
    }
    void AddProfile(string exe,string title)
    {
        var i=prefs.Games.FindIndex(x=>string.Equals(x.Exe,exe,StringComparison.OrdinalIgnoreCase));
        if(i<0){prefs.Games.Add(new Profile{Name=title,Exe=exe});i=prefs.Games.Count-1;}
        prefs.Selected=i;SavePrefs();ShowPage("Games");
    }
    void UseWindow()
    {
        if(windowBox?.SelectedItem is not GameWindow w)return;
        AddProfile(w.Exe,w.Title);
    }
    void Launch()
    {
        CommitProfile();
        if(Selected is not Profile p||!File.Exists(p.Exe)){Append("Select a valid executable profile.");return;}
        try{Process.Start(new ProcessStartInfo(p.Exe){UseShellExecute=true,WorkingDirectory=Path.GetDirectoryName(p.Exe)!});}
        catch(Exception e){Append("Launch failed: "+e.Message);}
    }
    void RefreshWindows()
    {
        long old=(windowBox?.SelectedItem as GameWindow)?.Handle??0;
        windows.Clear();
        foreach(var p in Process.GetProcesses()){
            using(p)try{
                if(p.Id==Environment.ProcessId||p.Id==worker?.Id||p.MainWindowHandle==IntPtr.Zero||string.IsNullOrWhiteSpace(p.MainWindowTitle))continue;
                string? exe=p.MainModule?.FileName;
                if(!string.IsNullOrEmpty(exe)&&!string.Equals(exe,engine,StringComparison.OrdinalIgnoreCase))
                    windows.Add(new GameWindow(p.Id,p.MainWindowHandle.ToInt64(),p.MainWindowTitle,exe));
            }catch{}
        }
        if(windowBox!=null){
            windowBox.BeginUpdate();windowBox.Items.Clear();foreach(var w in windows.OrderBy(x=>x.Title))windowBox.Items.Add(w);
            for(int i=0;i<windowBox.Items.Count;i++)if(((GameWindow)windowBox.Items[i]).Handle==old)windowBox.SelectedIndex=i;
            windowBox.EndUpdate();
        }
    }
    async Task RefreshHardware()
    {
        if(busy)return;busy=true;
        try{
            using var p=new Process{StartInfo=new ProcessStartInfo(engine,"--list"){UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true}};
            p.Start();var outTask=p.StandardOutput.ReadToEndAsync();var errTask=p.StandardError.ReadToEndAsync();
            using var timeout=new CancellationTokenSource(TimeSpan.FromSeconds(10));
            try{await p.WaitForExitAsync(timeout.Token);}catch{if(!p.HasExited)p.Kill(true);throw;}
            hardware=await outTask;string errors=await errTask;if(p.ExitCode!=0)throw new InvalidOperationException(errors);
            adapters.Clear();outputs.Clear();int adapterIndex=-1;
            foreach(var line in hardware.Split('\n')){
                var m=Regex.Match(line.Trim(),@"^(\d+): (.+?)(?: dedicated MiB=)(\d+)(.*)$");
                if(m.Success)adapterIndex=int.Parse(m.Groups[1].Value);
                else if(adapterIndex>=0&&line.Trim().StartsWith("output ")){var o=line.Trim()[7..].Split(" (")[0];if(!outputs.ContainsKey(adapterIndex))outputs[adapterIndex]=new();outputs[adapterIndex].Add(o);}
                if(m.Success&&!line.Contains("[software]")){
                    var id=m.Groups[2].Value;
                    adapters.Add(new Adapter(int.Parse(m.Groups[1].Value),m.Groups[1].Value+": "+id+" • "+m.Groups[3].Value+" MiB",id));
                }
            }
            if(hardwareText!=null)hardwareText.Text=hardware;LoadProfile();Append("Enumerated "+adapters.Count+" hardware adapters.");
        }catch(Exception e){Append("Adapter detection failed: "+e.Message);}
        finally{busy=false;}
    }
    bool Pair(Profile p,out int s,out int f)
    {
        int si=FindAdapter(p.Source,"vendor=0x1002"),fi=FindAdapter(p.FG,"vendor=0x10de");s=f=-1;
        if(si<0||fi<0||si==fi){Append("Select two distinct available GPUs under Frame Generation.");return false;}
        s=adapters[si].Index;f=adapters[fi].Index;return true;
    }
    void StartSelected()
    {
        if(worker!=null)return;CommitProfile();RefreshWindows();
        Profile? p=Selected;
        if(p is null){Append("Add a game profile first.");ShowPage("Games");return;}
        var w=windows.FirstOrDefault(x=>string.Equals(x.Exe,p.Exe,StringComparison.OrdinalIgnoreCase));
        if(w is null){Append("Start the game first, in windowed or borderless mode.");ShowPage("Games");return;}
        StartGame(p,w);
    }
    [System.Runtime.InteropServices.DllImport("user32.dll")]
    static extern bool IsIconic(IntPtr window);
    void StartGame(Profile p,GameWindow w,bool recovered=false)
    {
        if(IsIconic(new IntPtr(w.Handle))){
            suppressedPid=w.Pid;WebToast("Restore the game window and use Borderless or Windowed mode before enabling FG.");return;
        }
        if(!Pair(p,out int s,out int f))return;
        var args=new List<string>{"--hwnd",w.Handle.ToString(CultureInfo.InvariantCulture),"--source",s.ToString(),"--fg",f.ToString(),"--quality",p.Quality.ToString(),"--base-fps",p.Cap.ToString()};
        if(p.Fullscreen)args.Add("--fullscreen");if(p.Overlay)args.Add("--overlay");if(!p.ExperimentalPresent||p.Vsync||(p.FermiNative&&!p.SerialDelivery&&p.Mult!=1&&(!p.FastLegacy||p.ExperimentalPresent)))args.Add("--vsync");if(!p.ExperimentalPresent)args.Add("--legacy-present");if(p.Hud)args.Add("--hud");args.AddRange(new[]{"--hud-scale",Math.Clamp(p.HudScale,50,150).ToString(),"--hud-opacity",Math.Clamp(p.HudOpacity,35,100).ToString(),"--hud-corner",Math.Clamp(p.HudCorner,0,3).ToString()});if(p.FastLegacy&&!p.ExperimentalPresent)args.Add("--fast-legacy");if(p.Dedupe)args.Add("--dedupe");if(p.DynamicUpload)args.Add("--dynamic-upload");if(p.BlockingPresent)args.Add("--blocking-present");if(p.SerialDelivery)args.Add("--serial-delivery");if(p.FermiNative&&!p.SerialDelivery)args.Add("--fermi-native");if(p.FermiCache)args.Add("--fermi-cache");if(p.BlendFallback)args.Add("--blend-fallback");if(!p.Overlay&&!string.IsNullOrEmpty(p.Output))args.AddRange(new[]{"--output",p.Output});args.AddRange(new[]{"--pacing",Math.Clamp(p.Pacing,0,2).ToString(),"--transfer-height",p.TransferHeight.ToString(),"--multiplier",Math.Clamp(p.Mult,0,3).ToString(),"--output-height",p.OutputHeight.ToString(),"--enhance",Math.Clamp(p.Enhance,0,2).ToString()});
        ++launchGeneration;runningProfile=p;runningHandle=w.Handle;recoveryUsed=recovered;
        targetPid=w.Pid;manualProfile=new Profile{Name=p.Name,Quality=p.Quality,Exe=w.Exe};activeSourceIndex=s;activeFgIndex=f;csv.Clear();captureHistory.Clear();presentHistory.Clear();lastMetric="Waiting for capture…";memoryEvidence=fermiEvidence="";lastMetricAt=null;UpdateMetrics(null);
        csv.Add("utc,captured_consumed_fps,interpolation_present_fps,present_calls_fps,skipped,probable_duplicates,cuts,capture_to_upload_cpu_ms,pair_wall_ms,frame_payload_MBps,fg_gpu_ms,source_util_pct,source_temp_c,fg_util_pct,fg_temp_c,source_process_budget_pct,fg_process_budget_pct,readback_ready_ms,cpu_copy_ms,upload_call_ms,present_call_ms,handoff_queue_ms,present_drops,transfer_width,transfer_height,wgc_arrivals_fps,source_ready_fps");
        try{
            string eventName=@"Local\SplitFrame.Stop."+Guid.NewGuid().ToString("N");
            sessionTrace=null;verifiedDisplayedFps=null;verifiedDisplayAt=null;
            displayVerification="Unavailable — run a 20-second display verification during gameplay.";
            try{
                var dir=Path.Combine(root,"verification",Guid.NewGuid().ToString("N"));Directory.CreateDirectory(dir);
                sessionTrace=Path.Combine(dir,"mirage-present.csv");args.AddRange(new[]{"--present-trace",sessionTrace});
                Append("Automatic session evidence: "+dir);
                if(prefs.TelemetryUpload){
                    activeTelemetry=new TelemetrySession(sessionTrace,new{
                        game=Path.GetFileName(w.Exe),source=adapters.FirstOrDefault(a=>a.Index==s)?.Label,fg=adapters.FirstOrDefault(a=>a.Index==f)?.Label,
                        p.Quality,p.Mult,p.Pacing,p.OutputHeight,p.Enhance,p.Cap,p.TransferHeight,p.Fullscreen,p.Overlay,p.Vsync,p.ExperimentalPresent,EffectiveVsync=(!p.ExperimentalPresent||p.Vsync||(p.FermiNative&&!p.SerialDelivery&&p.Mult!=1&&(!p.FastLegacy||p.ExperimentalPresent)))&&!(p.FastLegacy&&!p.ExperimentalPresent),p.FastLegacy,p.Dedupe,
                        p.DynamicUpload,p.BlockingPresent,p.SerialDelivery,p.FermiNative,p.FermiCache,p.BlendFallback
                    });
                }
            }catch(Exception e){Append("Session evidence unavailable: "+e.Message);}
            stopEvent=new EventWaitHandle(false,EventResetMode.ManualReset,eventName);
            args.AddRange(new[]{"--stop-event",eventName});
            Run(args,false);
            if(prefs.AutoDisplayCheck&&worker is Process live)_=CheckAfterWarmup(live);
            else if(worker!=null)Append("Automatic display verification is disabled; run Verify displayed FPS during gameplay.");
        }catch(Exception e){Append("Session initialization failed: "+e.Message);}
        if(worker==null){targetPid=0;stopEvent?.Dispose();stopEvent=null;}
    }
    void StartDiagnostic(bool bench,int w,int h)
    {
        if(worker!=null){Append("Stop the active engine first.");return;}
        CommitProfile();
        var p=Selected??new Profile();
        if(!Pair(p,out int s,out int f))return;
        var args=new List<string>{bench?"--benchmark":"--self-test","--source",s.ToString(),"--fg",f.ToString(),"--quality",p.Quality.ToString()};
        if(bench)args.AddRange(new[]{"--width",w.ToString(),"--height",h.ToString()});
        Run(args,true);
    }
    void Run(List<string> args,bool test)
    {
        if(worker!=null)return;
        var info=new ProcessStartInfo(engine){UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true};
        foreach(var a in args)info.ArgumentList.Add(a);
        Process? p=null;
        try{
            p=new Process{StartInfo=info,EnableRaisingEvents=true};
            var session=test?null:activeTelemetry;
            p.OutputDataReceived+=(_,e)=>{session?.CaptureLine(e.Data);Dispatch(p,e.Data);};
            p.ErrorDataReceived+=(_,e)=>{session?.RecordError(e.Data);Dispatch(p,e.Data);};
            p.Exited+=(_,_)=>{try{p.WaitForExit();}catch(InvalidOperationException){}if(!closing&&IsHandleCreated)try{BeginInvoke(new Action(()=>Ended(p)));}catch(InvalidOperationException){}};
            p.Start();worker=p;diagnostic=test;p.BeginOutputReadLine();p.BeginErrorReadLine();Append(test?"Diagnostic started.":"Mirage starting.");
        }catch(Exception e){p?.Dispose();worker=null;if(!test)FinishTelemetry(null,"start-failed");Append("Engine start failed: "+e.Message);}
        RefreshStatus();
    }
    void Dispatch(Process p,string? line)
    {
        if(line is null||closing||!IsHandleCreated)return;
        try{BeginInvoke(new Action(()=>{if(worker!=p)return;if(line.StartsWith("MEMORY FG "))memoryEvidence=line;if(line.StartsWith("FERMI STAGES "))fermiEvidence=line;if(line.StartsWith("METRIC ")&&!diagnostic){var sample=line[7..];var fields=sample.Split(',');if(fields.Length!=26||fields.Any(x=>!double.TryParse(x,NumberStyles.Float,CultureInfo.InvariantCulture,out double n)||!double.IsFinite(n)))return;lastMetric=sample;lastMetricAt=DateTimeOffset.UtcNow;csv.Add(lastMetricAt.Value.ToString("O")+","+lastMetric);if(csv.Count>36001)csv.RemoveAt(1);UpdateMetrics(lastMetric);}else if(line.StartsWith("BENCH ")){Append("Benchmark (width,height,transfer ms,compute+readback ms,payload MB/s): "+line[6..]);}else Append(line);}));}catch(InvalidOperationException){}
    }
    async Task CheckAfterWarmup(Process live){
        await Task.Delay(4000);
        if(!closing&&worker==live&&prefs.AutoDisplayCheck&&!verifying)await VerifyDisplay();
    }
    async Task VerifyDisplay()
    {
        if(verifying)return;
        if(worker is not Process running||diagnostic||targetPid<=0||sessionTrace is null||manualProfile is null){Append("Start Mirage with a game before display verification.");return;}
        var pm=Path.Combine(AppContext.BaseDirectory,"PresentMon.exe");
        if(!File.Exists(pm)){Append("PresentMon.exe missing from the extracted package. Displayed FPS unavailable.");return;}
        int mid=running.Id,gid=targetPid;string trace=sessionTrace,game=Path.GetFileName(manualProfile.Exe);
        if(string.IsNullOrWhiteSpace(game)){Append("Game executable identity unavailable.");return;}
        verifying=true;using var cancel=new CancellationTokenSource(TimeSpan.FromSeconds(40));verificationCancel=cancel;
        displayVerification="Measuring ETW display events for 20 seconds; keep the gameplay window focused.";Append(displayVerification);
        try{
            var folder=Path.Combine(Path.GetDirectoryName(trace)!,Guid.NewGuid().ToString("N"));Directory.CreateDirectory(folder);
            var raw=Path.Combine(folder,"presentmon.csv");
            var info=new ProcessStartInfo(pm){UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true};
            foreach(string a in new[]{"--process_name","Mirage.exe","--process_name",game,"--v1_metrics","--qpc_time","--output_file",raw,"--session_name","SplitFrame-"+Guid.NewGuid().ToString("N"),"--timed","20","--terminate_after_timed","--no_console_stats"})info.ArgumentList.Add(a);
            using var proc=Process.Start(info)??throw new InvalidOperationException("PresentMon launch failed.");
            try{
                var stdout=proc.StandardOutput.ReadToEndAsync();var stderr=proc.StandardError.ReadToEndAsync();
                await proc.WaitForExitAsync(cancel.Token);
                var output=await stdout;var error=await stderr;
                if(proc.ExitCode!=0||!File.Exists(raw))throw new InvalidOperationException("PresentMon capture failed: "+(error+output).Trim());
                await Task.Delay(1500,cancel.Token);
                if(worker!=running||sessionTrace!=trace)throw new InvalidOperationException("Mirage session changed during capture.");
                var samples=new List<(string Label,double Fps,double P95,double P99,int Count)>();
                DisplayEvidence.Correlation? correlation=null;
                var result=await Task.Run(()=>DisplayEvidence.Analyze(raw,trace,mid,gid,
                    (label,fps,p95,p99,n)=>samples.Add((label,fps,p95,p99,n)),c=>correlation=c),cancel.Token);
                if(worker!=running||sessionTrace!=trace)return;
                foreach(var sample in samples){activeTelemetry?.RecordDisplay(sample.Label,sample.Fps,sample.P95,sample.Count,sample.P99);if(sample.Label=="Mirage"){verifiedDisplayedFps=sample.Fps;verifiedDisplayAt=DateTime.Now.ToString("HH:mm:ss");}}
                if(correlation!=null)activeTelemetry?.RecordCorrelation(correlation.Rows,correlation.Matched,correlation.MidpointShown,correlation.MidpointDropped,correlation.RealShown,correlation.RepeatShown,correlation.ContentShown,correlation.ContentUnique);
                File.WriteAllText(Path.Combine(folder,"summary.txt"),result);
                displayVerification=result;Append(result);Append("Display evidence: "+folder);
            }finally{if(!proc.HasExited){try{proc.Kill(true);await proc.WaitForExitAsync();}catch(InvalidOperationException){}}}
        }catch(Exception e){if(worker==running){displayVerification="Unavailable — "+e.Message;Append(displayVerification);activeTelemetry?.CaptureLine("ETW verification unavailable");}}
        finally{verificationCancel=null;verifying=false;PushWeb(true);}
    }
    async Task RecoverWindow(Profile profile,int pid,long oldHandle,int generation)
    {
        for(int i=0;i<12;i++){
            await Task.Delay(250);
            if(closing||worker!=null||generation!=launchGeneration||busy)return;
            try{using var game=Process.GetProcessById(pid);if(game.HasExited)return;}
            catch(ArgumentException){return;}catch(InvalidOperationException){return;}
            RefreshWindows();
            var replacement=windows.FirstOrDefault(x=>x.Pid==pid&&x.Handle!=oldHandle&&
                string.Equals(x.Exe,profile.Exe,StringComparison.OrdinalIgnoreCase));
            if(replacement==null||IsIconic(new IntPtr(replacement.Handle)))continue;
            Append("Game window replaced. Reconnecting once.");
            StartGame(profile,replacement,true);return;
        }
    }
    void Ended(Process p)
    {
        if(worker!=p)return;
        verificationCancel?.Cancel();
        int code=p.ExitCode;bool wasDiag=diagnostic;int pid=targetPid;
        worker=null;targetPid=0;diagnostic=false;p.Dispose();stopEvent?.Dispose();stopEvent=null;
        bool lost=!wasDiag&&code==42;
        if(!wasDiag){if(pid!=0)suppressedPid=pid;FinishTelemetry(code,lost?"window-closed":"engine-exited");}
        if(lost&&!recoveryUsed&&runningProfile is Profile profile)
            _=RecoverWindow(profile,pid,runningHandle,launchGeneration);
        if(code!=0&&!wasDiag&&!lost)WebToast("Mirage stopped. Check the engine log, restore the game window and try Borderless or Windowed mode.");
        Append((wasDiag?"Diagnostic":"Mirage")+" exited with code "+code+".");
        RefreshStatus();
    }
    void Stop(bool suppress,bool targetLost=false)
    {
        ++launchGeneration;
        if(worker is not Process p)return;
        verificationCancel?.Cancel();
        if(suppress&&targetPid!=0)suppressedPid=targetPid;
        bool wasDiag=diagnostic;int? code=null;string reason=targetLost?"target-closed":"stopped";
        worker=null;targetPid=0;diagnostic=false;
        try{if(!p.HasExited){if(stopEvent!=null)stopEvent.Set();else p.CloseMainWindow();if(!p.WaitForExit(4500)){reason=targetLost?"target-closed-forced-stop":"forced-stop";p.Kill(true);p.WaitForExit(1500);}}if(p.HasExited){p.WaitForExit();code=p.ExitCode;}}catch(Exception e){reason="stop-error";Append("Stop: "+e.Message);}
        if(!wasDiag)FinishTelemetry(code,reason);
        p.Dispose();stopEvent?.Dispose();stopEvent=null;Append("Mirage stopped.");RefreshStatus();
    }
    void Tick()
    {
        if(closing)return;
        RefreshWindows();PushWeb();
        if(suppressedPid!=0&&!windows.Any(w=>w.Pid==suppressedPid))suppressedPid=0;
        if(worker!=null&&!diagnostic&&targetPid!=0&&!windows.Any(w=>w.Pid==targetPid)){
            // A minimized or transitioning game may temporarily have no window.
            try{using var game=Process.GetProcessById(targetPid);if(!game.HasExited)return;}
            catch(ArgumentException){}catch(InvalidOperationException){}
            Stop(false,true);return;
        }
        if(worker==null&&!busy)_=TryUpload();
        if(worker!=null||busy||!prefs.Auto)return;
        foreach(var p in prefs.Games.Where(x=>x.Auto)){
            var w=windows.FirstOrDefault(x=>x.Pid!=suppressedPid&&string.Equals(x.Exe,p.Exe,StringComparison.OrdinalIgnoreCase));
            if(w!=null){StartGame(p,w);if(worker==null)suppressedPid=w.Pid;break;}
        }
    }
    void RefreshStatus()
    {
        status.Text=worker==null?"●  IDLE":diagnostic?"●  TESTING":"●  MIRAGE RUNNING";
        status.ForeColor=worker==null?Muted:Green;
        if(startButton!=null)startButton.Text=worker==null?"Start frame generation":"Stop Mirage";
        activeGame.Text=worker==null?"No active capture":diagnostic?"Running GPU diagnostics":manualProfile?.Name??"Active capture";
        if(worker==null||diagnostic){
            if(lastMetricAt.HasValue){activeGame.Text=(diagnostic?"Diagnostic running • ":"Stopped • ")+(manualProfile?.Name??"Last session")+" • Last sample "+lastMetricAt.Value.ToLocalTime().ToString("HH:mm:ss");}
            UpdateMetrics(null);
        }
        PushWeb(true);
    }
    void Append(string msg)
    {
        if(closing||log.IsDisposed)return;
        log.AppendText(DateTime.Now.ToString("HH:mm:ss")+"  "+msg+Environment.NewLine);
        if(log.TextLength>40000)log.Text=log.Text[^30000..];PushWeb();
    }
    void UpdateMetrics(string? data)
    {
        var v=(data??lastMetric).Split(',');
        double[] n=new double[26];
        bool valid=v.Length==26;
        if(valid)for(int i=0;i<26;i++)valid &= double.TryParse(v[i],NumberStyles.Float,CultureInfo.InvariantCulture,out n[i]);
        string V(int i)=>valid?n[i].ToString("0.0",CultureInfo.InvariantCulture):"—";
        capture.Text="CAPTURE  "+V(0)+" fps     ";generated.Text="FG  "+V(1)+" fps     ";presented.Text="PRESENT  "+V(2)+" fps";
        dropped.Text="SKIPPED  "+V(3)+"     ";transfer.Text="TRANSFER  "+V(6)+" ms     ";pair.Text="PAIR  "+V(7)+" ms     ";throughput.Text="PAYLOAD  "+V(8)+" MB/s     ";gpuTime.Text="FG GPU  "+(valid&&n[9]>=0?V(9):"—")+" ms";
        if(valid&&data!=null){captureHistory.Enqueue((float)n[0]);presentHistory.Enqueue((float)n[2]);while(captureHistory.Count>90)captureHistory.Dequeue();while(presentHistory.Count>90)presentHistory.Dequeue();}
        string Sensor(int i)=>valid&&n[i]>=0?V(i):"—";
        sourceSensors.Text="SOURCE  "+Sensor(10)+"% / "+Sensor(11)+"°C / budget "+Sensor(14)+"%     ";
        fgSensors.Text="FG  "+Sensor(12)+"% / "+Sensor(13)+"°C / budget "+Sensor(15)+"%";
        chart.Invalidate();PushWeb();
    }
    void DrawChart(object? sender,PaintEventArgs e)
    {
        var g=e.Graphics;g.SmoothingMode=SmoothingMode.AntiAlias;var rect=chart.ClientRectangle;
        float w=rect.Width-35,h=rect.Height-24;
        if(w<10||h<10)return;
        using var grid=new Pen(Line);
        for(int i=0;i<5;i++)g.DrawLine(grid,25,8+i*h/4,25+w,8+i*h/4);
        float max=Math.Max(60,presentHistory.DefaultIfEmpty(0).Max());
        void Plot(Queue<float> q,Color color){var a=q.ToArray();if(a.Length<2)return;using var pen=new Pen(color,2);var pts=a.Select((v,i)=>new PointF(25+i*w/Math.Max(1,a.Length-1),8+h-h*Math.Clamp(v/max,0,1))).ToArray();g.DrawLines(pen,pts);}
        Plot(captureHistory,Accent);Plot(presentHistory,Green);
    }
    void Export()
    {
        if(csv.Count<=1){Append("No session data to export.");return;}
        using var d=new SaveFileDialog{Filter="CSV|*.csv",FileName="splitframe-session.csv"};
        if(d.ShowDialog()==DialogResult.OK)try{File.WriteAllLines(d.FileName,csv);Append("CSV saved.");}catch(Exception e){Append(e.Message);}
    }
    void Restore(){Show();WindowState=FormWindowState.Normal;Activate();}
}
