using System;
using System.IO;
using System.Diagnostics;
using System.Linq;
using System.Collections.Generic;
using System.Drawing;
using System.Windows.Forms;
using System.Threading.Tasks;
using System.Globalization;
using System.Text.RegularExpressions;
using Microsoft.Win32;
class Center : Form {
    static string home=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"ZERO");
    static string bin=AppDomain.CurrentDomain.BaseDirectory;
    string session,installed;
    Process game;
    bool busy;
    TextBox path=new TextBox(),log=new TextBox();
    CheckBox probe=new CheckBox(),fermi=new CheckBox(),sample=new CheckBox(),all=new CheckBox();
    NumericUpDown target=new NumericUpDown();
    Label stats,subtitle;
    Button start,check,browse,stop;
    Timer timer=new Timer();
    TimeSpan cpu;
    Stopwatch clock=new Stopwatch();
    long last;
    int rows;
    List<PerformanceCounter> gpu=new List<PerformanceCounter>();
    void ReleaseCounters(){
        foreach(var counter in gpu)counter.Dispose();
        gpu.Clear();
    }
    string GpuUsage(){
        try{
            if(rows==2 || rows%30==0){
                ReleaseCounters();
                var engines=new PerformanceCounterCategory("GPU Engine");
                string prefix="pid_"+game.Id+"_";
                foreach(var id in engines.GetInstanceNames().Where(x=>x.StartsWith(prefix)&&x.EndsWith("_3D"))){
                    var counter=new PerformanceCounter("GPU Engine","Utilization Percentage",id,true);
                    gpu.Add(counter);counter.NextValue();
                }
                return "";
            }
            if(gpu.Count>0)return gpu.Max(c=>c.NextValue()).ToString("F1",CultureInfo.InvariantCulture);
        }catch(Exception e){if(rows==2)Say("GPU counters unavailable: "+e.Message);ReleaseCounters();}
        return "";
    }
    Color mint=Color.FromArgb(98,230,195),panel=Color.FromArgb(35,44,55);
    T Put<T>(T c,int x,int y,int w,int h,string title) where T:Control {
        c.SetBounds(x,y,w,h);c.Text=title;Controls.Add(c);return c;
    }
    Button Btn(int x,int y,int w,string title,Action fn){
        Button b=Put(new Button(),x,y,w,40,title);
        b.FlatStyle=FlatStyle.Flat;b.FlatAppearance.BorderSize=0;b.BackColor=panel;
        b.Click+=delegate{try{fn();}catch(Exception e){Say(e.Message);}};return b;
    }
    void Say(string s){
        log.AppendText(DateTime.Now.ToString("HH:mm:ss")+"   "+s+Environment.NewLine);
        if(session!=null)try{File.AppendAllText(Path.Combine(session,"events.log"),s+Environment.NewLine);}catch(Exception){}
    }
    static string Detect(){
        string saved=Path.Combine(home,"game.txt");
        if(File.Exists(saved)&&File.Exists(File.ReadAllText(saved)))return File.ReadAllText(saved);
        var dirs=new List<string>();
        foreach(var drive in DriveInfo.GetDrives())if(drive.DriveType==DriveType.Fixed)dirs.Add(drive.Name+"SteamLibrary");
        string steam=Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam","SteamPath",null) as string;
        if(steam!=null){
            dirs.Add(steam);string file=Path.Combine(steam,"steamapps","libraryfolders.vdf");
            if(File.Exists(file))foreach(Match m in Regex.Matches(File.ReadAllText(file),"\"path\"\\s+\"([^\"]+)\""))dirs.Add(m.Groups[1].Value.Replace(@"\\",@"\"));
        }
        return dirs.Select(d=>Path.Combine(d,@"steamapps\common\Prey\Binaries\Danielle\x64\Release\Prey.exe")).FirstOrDefault(File.Exists)??"";
    }
    Center(){
        if(File.Exists(home))home+="-Reports";
        Directory.CreateDirectory(home);
        Text="ZERO Control Center  /  Combined RT 1.2.2";Font=new Font("Segoe UI",10);BackColor=Color.FromArgb(16,22,29);ForeColor=Color.White;
        ClientSize=new Size(760,598);FormBorderStyle=FormBorderStyle.FixedSingle;MaximizeBox=false;StartPosition=FormStartPosition.CenterScreen;
        Put(new Label(),26,18,700,42,"ZERO    /    Control Center").Font=new Font("Segoe UI",20,FontStyle.Bold);
        subtitle=Put(new Label(),28,69,700,26,"PREY    /    DX11    /    Experimental visible-surface ray tracing");
        subtitle.ForeColor=mint;
        Put(path,28,108,572,30,"");path.BackColor=panel;path.ForeColor=Color.White;
        browse=Btn(612,101,120,"Browse",delegate{
            using(var d=new OpenFileDialog{Filter="Prey|Prey.exe"})if(d.ShowDialog()==DialogResult.OK)path.Text=d.FileName;
        });
        Put(probe,28,155,370,28,"Use installed ReShade with add-on support");
        Put(fermi,420,155,305,28,"GTX 570 queries + preflight");
        Put(sample,28,193,370,28,"Sample meshes during play (may stutter)");
        Put(new Label(),420,196,190,28,"RT FPS target");
        target.Minimum=30;target.Maximum=144;target.Value=60;Put(target,616,193,116,28,"60");
        start=Btn(28,242,208,"Launch / Attach",()=>Run(true));start.BackColor=mint;start.ForeColor=BackColor;
        check=Btn(246,242,148,"Run tests",()=>Run(false));
        stop=Btn(404,242,155,"Mark event",()=>Say("Gameplay marker at "+clock.ElapsedMilliseconds+" ms"));stop.Enabled=false;
        Btn(569,242,163,"Open reports",()=>Process.Start("explorer.exe","\""+home+"\""));
        stats=Put(new Label(),28,306,700,30,"Waiting for a session");
        Put(all,28,337,700,26,"Combined RT    /    reflections + shadows + AO + indirect + temporal");
        all.CheckedChanged+=delegate{if(all.Checked&&!busy)probe.Checked=true;};
        Put(log,28,370,704,205,"");log.Multiline=true;log.ReadOnly=true;log.ScrollBars=ScrollBars.Vertical;log.BackColor=panel;log.ForeColor=Color.White;log.BorderStyle=BorderStyle.None;log.Font=new Font("Consolas",10);
        try{path.Text=Detect();}catch(Exception e){Say(e.Message);}
        Say("Launch / Attach logs Prey. Run tests separately for CPU and WARP.");
        Say("Probe mode temporarily copies ZERO.addon64 beside Prey.exe.");
        Say("Leave probe off for process-only logging. Existing mods remain active.");
        timer.Interval=1000;timer.Tick+=OnTimer;
        FormClosing+=delegate(object sender,FormClosingEventArgs e){
            if(waiting){cancel=true;e.Cancel=true;return;}
            if(busy){e.Cancel=true;Say("Wait until testing finishes or Prey exits.");}
        };
    }
    string FileIn(string name){return Path.Combine(session,name);}
    static string Test(string name,string args){
        var info=new ProcessStartInfo(Path.Combine(bin,name),args){UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true};
        using(var p=Process.Start(info)){
            var output=p.StandardOutput.ReadToEndAsync();var err=p.StandardError.ReadToEndAsync();
            if(!p.WaitForExit(60000)){p.Kill();throw new Exception(name+" timed out");}
            string detail=output.Result+err.Result;
            if(p.ExitCode!=0)throw new Exception(name+" failed ("+p.ExitCode+") "+detail);
            return detail.Trim();
        }
    }
    void OnTimer(object sender,EventArgs e){
        try{Tick();}catch(Exception err){
            Say(err.Message);
            if(game!=null){timer.Tick-=OnTimer;timer.Tick+=WaitForExit;}
        }
    }
    void WaitForExit(object sender,EventArgs e){
        if(game!=null&&game.HasExited){timer.Tick-=WaitForExit;timer.Tick+=OnTimer;Finish();}
    }
    void Lock(bool b){busy=b;start.Enabled=check.Enabled=browse.Enabled=probe.Enabled=fermi.Enabled=path.Enabled=!b;}
    bool waiting,cancel;
    System.IO.MemoryMappedFiles.MemoryMappedFile channel;
    static Process FindGame(string exe){
        Process match=null;
        foreach(var p in Process.GetProcessesByName("Prey")){
            try{
                if(match==null&&!p.HasExited&&String.Equals(p.MainModule.FileName,exe,StringComparison.OrdinalIgnoreCase)){
                    match=p;continue;
                }
            }catch(System.ComponentModel.Win32Exception){}catch(InvalidOperationException){}
            p.Dispose();
        }
        return match;
    }
    static Process Request(string exe,string args){
        if(exe.IndexOf(@"\steamapps\common\",StringComparison.OrdinalIgnoreCase)>=0)
            return Process.Start(new ProcessStartInfo("steam://rungameid/480490"){UseShellExecute=true});
        var info=new ProcessStartInfo(exe,args){WorkingDirectory=Path.GetDirectoryName(exe),UseShellExecute=false};
        info.EnvironmentVariables.Remove("ZERO_SESSION");
        return Process.Start(info);
    }
    void Connect(Process p){
        game=p;
        if(probe.Checked){
            try{
                channel=System.IO.MemoryMappedFiles.MemoryMappedFile.CreateNew(@"Local\ZERO.Prey."+p.Id,256);
                using(var view=channel.CreateViewStream()){
                    var data=System.Text.Encoding.Unicode.GetBytes(Path.GetFileName(session)+"\0");
                    view.Write(data,0,data.Length);
                }
            }catch(Exception e){Say("Probe link failed: "+e.Message);}
        }
        cpu=p.TotalProcessorTime;clock.Restart();last=0;rows=0;
        Say("Connected to Prey PID "+p.Id+"  |  "+session);
        stats.Text="Recording Prey PID "+p.Id;timer.Start();stop.Enabled=true;
    }
    async void Run(bool launch){
        Lock(true);
        try{
            session=Path.Combine(home,DateTime.Now.ToString("yyyyMMdd-HHmmss")+"-"+Guid.NewGuid().ToString("N").Substring(0,5));
            Directory.CreateDirectory(session);Say("Report folder "+session);
            if(!launch){
            stats.Text="Running preflight";
            Say(await Task.Run(()=>Test("zero-geometry-test.exe","")));
            Say(await Task.Run(()=>Test("zero-d3d-capture-test.exe","")));
            if(fermi.Checked)Say(await Task.Run(()=>Test("zero-d3d-capture-test.exe","--fermi")));
            stats.Text="Preflight passed";
            Lock(false);return;}
            string exe=Path.GetFullPath(path.Text.Trim().Trim('"'));
            if(!File.Exists(exe)||!Path.GetFileName(exe).Equals("Prey.exe",StringComparison.OrdinalIgnoreCase))throw new Exception("Browse to Prey.exe.");
            try{File.WriteAllText(Path.Combine(home,"game.txt"),exe);}catch(Exception err){Say(err.Message);}
            WriteControls();
            File.WriteAllText(FileIn("process.csv"),"elapsed_ms,prey_cpu_percent,working_set_bytes,busiest_3d_engine_percent\r\n");
            var running=FindGame(exe);
            if(running!=null){
                Say("Already running. Only previously loaded probes can supply DX11 data.");
                Connect(running);return;
            }
            if(probe.Checked){
                string dst=Path.Combine(Path.GetDirectoryName(exe),"ZERO.addon64");
                try{
                    Stage(Path.Combine(bin,"ZERO.addon64"),dst);

                }catch(Exception err){
                    Say("Probe unavailable at "+dst+" ("+err.Message+"). Continuing with process logging only.");
                }
            }
            Say("Requesting "+exe);
            waiting=true;cancel=false;
            try{using(var request= Request(exe,"")){}}
            catch(Exception err){Say(err.ToString());}
            Say("If Prey does not open, start it manually in Steam. Close this window to cancel.");
            for(int i=0;i<180&&!cancel;i++){
                stats.Text="Waiting for Prey  /  "+(90-i/2)+" seconds remaining";
                await Task.Delay(500);
                if(cancel)break;
                var found=FindGame(exe);
                if(found==null)continue;
                await Task.Delay(1500);
                if(found.HasExited||cancel){found.Dispose();continue;}
                waiting=false;Connect(found);return;
            }
            waiting=false;Cleanup();Lock(false);
            if(cancel){Close();return;}
            stats.Text="No matching Prey process. Check the selected path and use Launch / Attach again.";
            Say(stats.Text);
        }catch(Exception e){waiting=false;Say(e.ToString());stats.Text="Stopped. See log.";Cleanup();Lock(false);}
    }
    string currentControls;
    void WriteControls(){
        string value=target.Value+" "+(sample.Checked?"1":"0")+" "+(all.Checked?"1":"0")+" "+(fermi.Checked?"1":"0");
        if(currentControls==value&&File.Exists(FileIn("controls.txt")))return;
        File.WriteAllText(FileIn("controls.txt"),value);currentControls=value;
    }
    string LightingStatus(){
        if(!all.Checked)return "Probe connected";
        try{
            using(var f=new FileStream(FileIn("lighting.csv"),FileMode.Open,FileAccess.Read,FileShare.ReadWrite)){
                f.Seek(Math.Max(0,f.Length-2048),SeekOrigin.Begin);
                using(var reader=new StreamReader(f)){
                    var lines=reader.ReadToEnd().Split(new[]{'\n'},StringSplitOptions.RemoveEmptyEntries);
                    if(lines.Length==0)return "RT waiting";
                    var parts=lines.Last().Trim().Split(',');
                    if(parts.Length!=13||parts[12]=="status")return "RT waiting";
                    return parts[12]=="submitted"?"RT "+parts[1]+" / "+parts[4]+" rays":parts[12];
                }
            }
        }catch(IOException){return "RT waiting";}
    }
    void Tick(){
        if(game.HasExited){Say("Prey exited.");Finish();return;}
        game.Refresh();long ms=clock.ElapsedMilliseconds;var t=game.TotalProcessorTime;
        double usage=(t-cpu).TotalMilliseconds*100/Math.Max(1,ms-last)/Environment.ProcessorCount;
        cpu=t;last=ms;rows++;WriteControls();
        File.AppendAllText(FileIn("process.csv"),String.Format(CultureInfo.InvariantCulture,"{0},{1:F2},{2},{3}\r\n",ms,usage,game.WorkingSet64,GpuUsage()));
        stats.Text=String.Format("Prey    {0:F1}% CPU    /    {1} MB    /    {2}",usage,game.WorkingSet64/1048576,File.Exists(FileIn("frames.csv"))?LightingStatus():"No frame stream");
    }
    string backup;
    byte[] stagedHash;
    static byte[] Digest(string path){
        using(var sha=System.Security.Cryptography.SHA256.Create())
        using(var stream=File.OpenRead(path))return sha.ComputeHash(stream);
    }
    void Stage(string src,string dst){
        var hash=Digest(src);
        if(File.Exists(dst)&&Digest(dst).SequenceEqual(hash)){
            Say("Reusing identical ZERO add-on. Existing file will stay in place.");
            return;
        }
        string unique=dst+"."+Guid.NewGuid().ToString("N");
        string tmp=unique+".tmp",old=null;
        File.Copy(src,tmp,false);
        try{
            if(!Digest(tmp).SequenceEqual(hash))throw new IOException("Probe copy verification failed");
            if(File.Exists(dst)){
                if((File.GetAttributes(dst)&FileAttributes.ReparsePoint)!=0)throw new IOException("Linked add-on left untouched");
                old=unique+".bak";
                File.Replace(tmp,dst,old);
            }else File.Move(tmp,dst);
            installed=dst;backup=old;stagedHash=hash;
        }finally{if(File.Exists(tmp))File.Delete(tmp);}
        Say(old==null?"Temporary add-on installed.":"Previous add-on backed up at "+old);
    }
    void Cleanup(){
        if(channel!=null){channel.Dispose();channel=null;}
        if(installed==null)return;
        try{
            if(File.Exists(installed)){
                if(!Digest(installed).SequenceEqual(stagedHash)){
                    Say("Add-on changed during play. Preserved it and any backup. "+backup);return;
                }
                if(backup!=null)File.Replace(backup,installed,null);
                else File.Delete(installed);
            }else if(backup!=null)File.Move(backup,installed);
            Say(backup==null?"Temporary add-on removed.":"Previous add-on restored.");
        }catch(Exception e){Say("Cleanup failed for "+installed+" Backup: "+backup+" "+e.Message);}
        finally{installed=null;backup=null;stagedHash=null;}
    }
    void CheckStage(string dir){
        string src=Path.Combine(dir,"source"),dst=Path.Combine(dir,"ZERO.addon64");
        File.WriteAllText(src,"new");
        Stage(src,dst);Cleanup();
        if(File.Exists(dst))throw new Exception("Temporary file leaked");
        File.Copy(src,dst);Stage(src,dst);Cleanup();Stage(dst,dst);Cleanup();
        if(File.ReadAllText(dst)!="new")throw new Exception("Existing file lost");
        File.WriteAllText(dst,"old");Stage(src,dst);
        if(File.ReadAllText(dst)!="new"||File.ReadAllText(backup)!="old")throw new Exception("Backup mismatch");
        Cleanup();
        if(File.ReadAllText(dst)!="old")throw new Exception("Restore failed");
        Stage(src,dst);File.WriteAllText(dst,"changed");string saved=backup;Cleanup();
        if(File.ReadAllText(dst)!="changed"||File.ReadAllText(saved)!="old")throw new Exception("External edit lost");
        using(File.Open(dst,FileMode.Open,FileAccess.Read,FileShare.None)){
            try{Stage(src,dst);throw new Exception("Expected lock failure");}catch(IOException){}
        }
    }
    static IEnumerable<string> ReadShared(string file){
        if(!File.Exists(file))yield break;
        using(var stream=new FileStream(file,FileMode.Open,FileAccess.Read,FileShare.ReadWrite))
        using(var reader=new StreamReader(stream)){
            reader.ReadLine();while(!reader.EndOfStream)yield return reader.ReadLine();
        }
    }
    static string Summary(string dir,int rows){
        var intervals=new List<double>();int captured=0,composites=0;
        foreach(string line in ReadShared(Path.Combine(dir,"frames.csv"))){
            var fields=line.Split(',');double ms;
            if(fields.Length==9&&fields[8]=="1")composites++;
            if(fields.Length==9&&double.TryParse(fields[1],NumberStyles.Float,CultureInfo.InvariantCulture,out ms)&&ms>0&&ms<60000)intervals.Add(ms);
        }
        foreach(string line in ReadShared(Path.Combine(dir,"geometry.csv")))if(line.EndsWith(",ok"))captured++;
        long rays=0;int updates=0,spikes=intervals.Count(x=>x>33.33);
        foreach(string line in ReadShared(Path.Combine(dir,"lighting.csv"))){
            var fields=line.Split(',');int count;
            if(fields.Length==13&&fields[12]=="submitted"&&int.TryParse(fields[4],out count)){updates++;rays+=count;}
        }
        intervals.Sort();
        string timing=intervals.Count==0?"No present samples":String.Format(CultureInfo.InvariantCulture,"{0:F1} presents/s, P95 {1:F2} ms",1000/intervals.Average(),intervals[(int)Math.Ceiling(.95*intervals.Count)-1]);
        return timing+" | "+captured+" mesh samples | "+rows+" process samples | "+composites+" RT submissions | "+updates+" lighting updates | "+rays+" rays | "+spikes+" intervals over 33.33 ms";
    }
    void Finish(){
        if(game!=null&&!game.HasExited){
            Say("Exit Prey to finish the report and unload the add-on.");return;
        }
        timer.Stop();stop.Enabled=false;
        try{stats.Text=Summary(session,rows);Say(stats.Text);File.WriteAllText(FileIn("summary.txt"),stats.Text);}
        finally{ReleaseCounters();Cleanup();Lock(false);if(game!=null)game.Dispose();game=null;}
    }
    [STAThread] static int Main(string[] args){
        if(args.Contains("--fake-game")){System.Threading.Thread.Sleep(4000);return 0;}
        try{
        Application.EnableVisualStyles();
        if(args.Contains("--test")){
            using(var form=new Center()){
                var dir=Directory.CreateDirectory(Path.Combine(Path.GetTempPath(),Guid.NewGuid().ToString())).FullName;
                try{
                    form.CheckStage(dir);
                    string exe=Path.Combine(dir,"Prey.exe");
                    File.Copy(Application.ExecutablePath,exe);
                    form.session=dir;form.probe.Checked=true;
                    using(var request=Request(exe,"--fake-game")){
                        System.Threading.Thread.Sleep(500);
                        var found=FindGame(exe);
                        if(found==null||found.Id!=request.Id)return 3;
                        form.Connect(found);
                        form.Tick();
                        if(!File.Exists(form.FileIn("process.csv"))||form.channel==null)return 4;
                        if(!request.WaitForExit(10000))return 5;
                        form.Tick();
                        if(!File.Exists(form.FileIn("summary.txt"))||form.channel!=null)return 6;
                    }
                    File.WriteAllText(Path.Combine(dir,"frames.csv"),"header\n1,10,0,0,0,0,50,2,0\n2,30,0,0,0,0,50,2,0\n");
                    if(!Summary(dir,2).Contains("50.0 presents/s, P95 30.00"))return 2;
                    Test("zero-geometry-test.exe","");Test("zero-d3d-capture-test.exe","");
                }finally{Directory.Delete(dir,true);}
            }
            return 0;
        }
        Application.Run(new Center());return 0;
        }catch(Exception err){
            if(args.Contains("--test"))Console.Error.WriteLine(err);
            else MessageBox.Show(err.ToString(),"ZERO startup failure");
            return 1;
        }
    }
}
