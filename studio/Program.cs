using System.Diagnostics;
using System.Globalization;
using System.Text.Json;
using System.Text.RegularExpressions;
using Microsoft.Win32;
using System.Drawing.Drawing2D;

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
    public int Cap {get;set;} = 60;
    public string Output {get;set;} = "";
    public bool Fullscreen {get;set;}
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
    EventWaitHandle? stopEvent;
    int targetPid=0,suppressedPid=0;
    bool diagnostic=false, busy=false, loading=false, closing=false;
    string current="Dashboard",hardware="",lastMetric="No telemetry yet";
    Profile? manualProfile;
    Profile? Selected=>prefs.Selected>=0&&prefs.Selected<prefs.Games.Count?prefs.Games[prefs.Selected]:null;

    public Studio(bool startTray)
    {
        Text="SplitFrame Studio • Mirage v0.2";
        Size=new Size(1180,790); MinimumSize=new Size(900,650); StartPosition=FormStartPosition.CenterScreen;
        BackColor=Bg;ForeColor=TextColor;Font=new Font("Segoe UI",10);
        Directory.CreateDirectory(root);LoadPrefs();
        var sidebar=new Panel{Dock=DockStyle.Left,Width=228,BackColor=Side,Padding=new Padding(16,24,16,16)};
        var brand=Label("◈  SplitFrame\n      S T U D I O",17,Accent);brand.Dock=DockStyle.Top;brand.Height=77;
        var navStack=new FlowLayoutPanel{Dock=DockStyle.Fill,FlowDirection=FlowDirection.TopDown,WrapContents=false,AutoScroll=true};
        foreach(var title in new[]{"Dashboard","Games","Frame Generation","Hardware","Settings"}){
            var b=Button(title,false);b.Width=190;b.Height=44;b.TextAlign=ContentAlignment.MiddleLeft;
            b.Click+=(_,_)=>ShowPage(title);nav.Add(title,b);navStack.Controls.Add(b);
        }
        var footer=Label("●  MIRAGE 0.2 / EXPERIMENTAL",9,Muted);footer.Dock=DockStyle.Bottom;footer.Height=40;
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
        FormClosing+=(_,_)=>{closing=true;timer.Stop();Stop(false);SavePrefs();tray.Visible=false;tray.Dispose();};
        timer.Tick+=(_,_)=>Tick();
        Shown+=async (_,_)=>{ShowPage("Dashboard");await RefreshHardware();RefreshWindows();timer.Start();if(startTray){WindowState=FormWindowState.Minimized;Hide();}};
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
        Add(page,Card("DIAGNOSTICS",Label("Capture and presentation counts are not game-native FPS. GPU vendor sensors and local process VRAM budget utilization appear when supported; no measured scanout rate.",9,Muted),log,Row(export)));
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
        Add(page,Card("INTERPOLATION",Label("Multiplier: 2× (fixed)"),Label("Motion search preset"),Row(qualityBox),Label("Maximum unique capture sampling FPS (source-driven)"),Row(capBox),Label("FG output display"),Row(outputBox),fullBox,Label("Native output resolution; motion-map resolution varies by preset. Same-monitor full-screen is intentionally not enabled in Studio.",9,Muted),Row(save)));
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
    void StartGame(Profile p,GameWindow w)
    {
        if(!Pair(p,out int s,out int f))return;
        var args=new List<string>{"--hwnd",w.Handle.ToString(CultureInfo.InvariantCulture),"--source",s.ToString(),"--fg",f.ToString(),"--quality",p.Quality.ToString(),"--base-fps",p.Cap.ToString()};
        if(p.Fullscreen)args.Add("--fullscreen");if(!string.IsNullOrEmpty(p.Output))args.AddRange(new[]{"--output",p.Output});
        targetPid=w.Pid;manualProfile=p;csv.Clear();captureHistory.Clear();presentHistory.Clear();lastMetric="Waiting for capture…";
        csv.Add("utc,captured_unique_fps,interpolation_present_fps,present_calls_fps,skipped,probable_duplicates,cuts,capture_to_upload_cpu_ms,pair_wall_ms,frame_payload_MBps,fg_gpu_ms,source_util_pct,source_temp_c,fg_util_pct,fg_temp_c,source_process_budget_pct,fg_process_budget_pct");
        try{
            string eventName=@"Local\SplitFrame.Stop."+Guid.NewGuid().ToString("N");
            stopEvent=new EventWaitHandle(false,EventResetMode.ManualReset,eventName);
            args.AddRange(new[]{"--stop-event",eventName});
            Run(args,false);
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
            p.OutputDataReceived+=(_,e)=>Dispatch(p,e.Data);
            p.ErrorDataReceived+=(_,e)=>Dispatch(p,e.Data);
            p.Exited+=(_,_)=>{if(!closing&&IsHandleCreated)try{BeginInvoke(new Action(()=>Ended(p)));}catch(InvalidOperationException){}};
            p.Start();worker=p;diagnostic=test;p.BeginOutputReadLine();p.BeginErrorReadLine();Append(test?"Diagnostic started.":"Mirage starting.");
        }catch(Exception e){p?.Dispose();worker=null;Append("Engine start failed: "+e.Message);}
        RefreshStatus();
    }
    void Dispatch(Process p,string? line)
    {
        if(line is null||closing||!IsHandleCreated)return;
        try{BeginInvoke(new Action(()=>{if(worker!=p)return;if(line.StartsWith("METRIC ")){lastMetric=line[7..];csv.Add(DateTime.UtcNow.ToString("O")+","+lastMetric);if(csv.Count>36001)csv.RemoveAt(1);UpdateMetrics(lastMetric);}else if(line.StartsWith("BENCH ")){Append("Benchmark (width,height,transfer ms,compute+readback ms,payload MB/s): "+line[6..]);}else Append(line);}));}catch(InvalidOperationException){}
    }
    void Ended(Process p)
    {
        if(worker!=p)return;
        int code=p.ExitCode;bool wasDiag=diagnostic;int pid=targetPid;
        worker=null;targetPid=0;diagnostic=false;p.Dispose();stopEvent?.Dispose();stopEvent=null;
        if(!wasDiag&&pid!=0)suppressedPid=pid;
        Append((wasDiag?"Diagnostic":"Mirage")+" exited with code "+code+".");
        RefreshStatus();
    }
    void Stop(bool suppress)
    {
        if(worker is not Process p)return;
        if(suppress&&targetPid!=0)suppressedPid=targetPid;
        worker=null;targetPid=0;diagnostic=false;
        try{if(!p.HasExited){if(stopEvent!=null)stopEvent.Set();else p.CloseMainWindow();if(!p.WaitForExit(1500)){p.Kill(true);p.WaitForExit(1500);}}}catch(Exception e){Append("Stop: "+e.Message);}
        p.Dispose();stopEvent?.Dispose();stopEvent=null;Append("Mirage stopped.");RefreshStatus();
    }
    void Tick()
    {
        if(closing)return;
        RefreshWindows();
        if(suppressedPid!=0&&!windows.Any(w=>w.Pid==suppressedPid))suppressedPid=0;
        if(worker!=null&&!diagnostic&&targetPid!=0&&!windows.Any(w=>w.Pid==targetPid)){Stop(false);return;}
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
    }
    void Append(string msg)
    {
        if(closing||log.IsDisposed)return;
        log.AppendText(DateTime.Now.ToString("HH:mm:ss")+"  "+msg+Environment.NewLine);
        if(log.TextLength>40000)log.Text=log.Text[^30000..];
    }
    void UpdateMetrics(string? data)
    {
        var v=(data??lastMetric).Split(',');
        double[] n=new double[16];
        bool valid=v.Length==16;
        if(valid)for(int i=0;i<16;i++)valid &= double.TryParse(v[i],NumberStyles.Float,CultureInfo.InvariantCulture,out n[i]);
        string V(int i)=>valid?n[i].ToString("0.0",CultureInfo.InvariantCulture):"—";
        capture.Text="CAPTURE  "+V(0)+" fps     ";generated.Text="FG  "+V(1)+" fps     ";presented.Text="PRESENT  "+V(2)+" fps";
        dropped.Text="SKIPPED  "+V(3)+"     ";transfer.Text="TRANSFER  "+V(6)+" ms     ";pair.Text="PAIR  "+V(7)+" ms     ";throughput.Text="PAYLOAD  "+V(8)+" MB/s     ";gpuTime.Text="FG GPU  "+(valid&&n[9]>=0?V(9):"—")+" ms";
        if(valid&&data!=null){captureHistory.Enqueue((float)n[0]);presentHistory.Enqueue((float)n[2]);while(captureHistory.Count>90)captureHistory.Dequeue();while(presentHistory.Count>90)presentHistory.Dequeue();}
        string Sensor(int i)=>valid&&n[i]>=0?V(i):"—";
        sourceSensors.Text="SOURCE  "+Sensor(10)+"% / "+Sensor(11)+"°C / budget "+Sensor(14)+"%     ";
        fgSensors.Text="FG  "+Sensor(12)+"% / "+Sensor(13)+"°C / budget "+Sensor(15)+"%";
        chart.Invalidate();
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
