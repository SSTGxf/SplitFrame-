using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace SplitFrameStudio;

// Upload only numeric evidence and selected engine messages, never raw desktop captures,
// the profile database, paths, authentication tokens, or arbitrary application logs.
internal sealed class TelemetrySession
{
    internal const string Repository="SSTGxf/SplitFrame-Telemetry";
    internal const int ChunkBytes=384*1024;
    readonly object gate=new();
    readonly Queue<string> messages=new();
    readonly string trace;
    readonly object settings;
    readonly DateTimeOffset started=DateTimeOffset.UtcNow;
    readonly string id=DateTime.UtcNow.ToString("yyyyMMdd'T'HHmmssfff'Z'",System.Globalization.CultureInfo.InvariantCulture)+"-"+Guid.NewGuid().ToString("N");
    int finished;
    internal TelemetrySession(string tracePath,object snapshot){trace=tracePath;settings=snapshot;}
    internal void RecordDisplay(string label,double fps,double p95,int intervals,double p99=-1){
        if((label!="Game"&&label!="Mirage")||!double.IsFinite(fps)||!double.IsFinite(p95)||!double.IsFinite(p99)||intervals<3)return;
        CaptureLine(FormattableString.Invariant($"ETW {label} displayedFps={fps:F2} p95Ms={p95:F2} p99Ms={p99:F2} intervals={intervals}"));
    }
    internal void RecordCorrelation(int rows,int matched,int midpointShown,int midpointDropped,int realShown,int repeatShown,int contentShown,int contentUnique){
        CaptureLine(FormattableString.Invariant($"ETW correlation rows={rows} matched={matched} midpointShown={midpointShown} midpointDropped={midpointDropped} realShown={realShown} repeatShown={repeatShown} contentShown={contentShown} contentUnique={contentUnique}"));
    }
    internal void RecordError(string? line){
        if(string.IsNullOrWhiteSpace(line))return;
        // Never upload arbitrary stderr, driver text, filenames or window titles.
        var hr=System.Text.RegularExpressions.Regex.Match(line,@"^Mirage HRESULT 0x([0-9a-fA-F]{1,8}):");
        string code=hr.Success?"hresult-"+hr.Groups[1].Value:
            line.Contains("Source hidden or minimized")?"window-hidden":
            line.Contains("No new source frames")?"capture-timeout":
            line.Contains("Selected FG output")?"output-unavailable":
            line.Contains("Windows Graphics Capture unsupported")?"capture-unsupported":
            line.Contains("distinct hardware adapters")?"adapter-selection":"engine-error";
        CaptureLine("ENGINE ERROR "+code);
    }
    internal void CaptureLine(string? line)
    {
        if(line==null||line.Length>4096)return;
        string[] prefixes={"ETW ","PCIE ","ENGINE ERROR ","PIPELINE ","DELIVERY STATUS ","MEMORY FG ","FERMI STAGES ","FG CONTENT ","MODE requested=","FABRIC upload=","PRESENT ","SCHEDULER ","DELIVERY ","FERMI NATIVE:","CAPTURE WARNING:","RESIZE ","OUTPUT ROUTE ","SHUTDOWN "};
        if(!prefixes.Any(p=>line.StartsWith(p,StringComparison.Ordinal)))return;
        // No arbitrary file paths or URI-bearing strings. Output route may include a
        // Windows display device path: redact it rather than exporting device identifiers.
        if(line.Contains('\\')||line.Contains("://",StringComparison.Ordinal))return;
        lock(gate){while(messages.Count>=2400)messages.Dequeue();messages.Enqueue(line);}
    }
    internal string? Finish(string queue,int? exitCode,string reason)
    {
        if(Interlocked.Exchange(ref finished,1)!=0)return null;
        Directory.CreateDirectory(queue);
        string tmp=Path.Combine(queue,".tmp-"+id),final=Path.Combine(queue,id);
        Directory.CreateDirectory(tmp);
        var files=new List<object>();
        try{
            foreach(var (source,label) in new[]{(trace,"present"),(trace+".metrics.csv","metrics"),(trace+".content.csv","content")}){
                if(!File.Exists(source))continue;
                using var stream=new FileStream(source,FileMode.Open,FileAccess.Read,FileShare.ReadWrite|FileShare.Delete);
                using var reader=new StreamReader(stream);
                var header=reader.ReadLine();
                if(string.IsNullOrEmpty(header))continue;
                int part=0,bytes=Encoding.UTF8.GetByteCount(header)+1,rows=0,total=0;
                var block=new StringBuilder().Append(header).Append('\n');
                void Flush(){
                    if(rows==0)return;
                    string name=label+"-"+(++part).ToString("D4")+".csv";
                    File.WriteAllText(Path.Combine(tmp,name),block.ToString(),new UTF8Encoding(false));
                    files.Add(new{name,rows});
                    total+=rows;rows=0;block.Clear().Append(header).Append('\n');bytes=Encoding.UTF8.GetByteCount(header)+1;
                }
                string? line;while((line=reader.ReadLine())!=null){
                    int n=Encoding.UTF8.GetByteCount(line)+1;
                    // Only the known engine-generated numeric/enum CSVs are accepted.
                    // Reject malformed or huge lines, never split a CSV row.
                    if(n>16384||line.Any(c=>!(char.IsAsciiLetterOrDigit(c)||" ,._+-".Contains(c))))continue;
                    if(bytes+n>ChunkBytes)Flush();
                    block.Append(line).Append('\n');bytes+=n;rows++;
                }
                Flush();
            }
            string log;lock(gate)log=string.Join("\n",messages);
            if(log.Length>0){
                int part=0;var block=new StringBuilder();int bytes=0;
                foreach(var line in log.Split('\n')){
                    int n=Encoding.UTF8.GetByteCount(line)+1;
                    if(bytes+n>ChunkBytes&&block.Length>0){string name="engine-"+(++part).ToString("D4")+".txt";File.WriteAllText(Path.Combine(tmp,name),block.ToString(),new UTF8Encoding(false));files.Add(new{name});block.Clear();bytes=0;}
                    block.AppendLine(line);bytes+=n;
                }
                if(block.Length>0){string name="engine-"+(++part).ToString("D4")+".txt";File.WriteAllText(Path.Combine(tmp,name),block.ToString(),new UTF8Encoding(false));files.Add(new{name});}
            }
            var ended=DateTimeOffset.UtcNow;
            File.WriteAllText(Path.Combine(tmp,"manifest.json"),JsonSerializer.Serialize(new{
                schema=1,sessionId=id,version="0.5.4",startedUtc=started,endedUtc=ended,durationSeconds=(ended-started).TotalSeconds,
                exitCode,reason,settings,files
            },new JsonSerializerOptions{WriteIndented=true}));
            Directory.Move(tmp,final);return final;
        }catch{try{Directory.Delete(tmp,true);}catch{}throw;}
    }
}

internal static class TelemetryUpload
{
    internal static string[] Pending(string queue)=>Directory.Exists(queue)?Directory.GetDirectories(queue).Where(d=>!Path.GetFileName(d).StartsWith('.')&&File.Exists(Path.Combine(d,"manifest.json"))&&!File.Exists(Path.Combine(d,".uploaded"))).OrderBy(d=>d,StringComparer.Ordinal).ToArray():Array.Empty<string>();
    internal static string BlobSha(byte[] bytes){
        byte[] header=Encoding.ASCII.GetBytes("blob "+bytes.Length+"\0");
        return Convert.ToHexString(SHA1.HashData(header.Concat(bytes).ToArray())).ToLowerInvariant();
    }
    internal static string[] UploadOrder(string dir)=>Directory.GetFiles(dir).Where(p=>!Path.GetFileName(p).StartsWith('.')&&Path.GetFileName(p)!="manifest.json").OrderBy(p=>p,StringComparer.Ordinal).Append(Path.Combine(dir,"manifest.json")).ToArray();
    static async Task<(int Code,string Output)> Gh(string[] args,string? input,CancellationToken cancellation){
        var info=new ProcessStartInfo("gh"){UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true,RedirectStandardInput=input!=null};
        info.Environment["GH_PROMPT_DISABLED"]="1";info.Environment["GH_NO_UPDATE_NOTIFIER"]="1";info.Environment["GH_HOST"]="github.com";
        foreach(var arg in args)info.ArgumentList.Add(arg);
        using var p=new Process{StartInfo=info};p.Start();
        using var timeout=CancellationTokenSource.CreateLinkedTokenSource(cancellation);timeout.CancelAfter(TimeSpan.FromSeconds(40));
        var stdout=p.StandardOutput.ReadToEndAsync();var stderr=p.StandardError.ReadToEndAsync();
        try{
            if(input!=null){await p.StandardInput.WriteAsync(input.AsMemory(),timeout.Token);p.StandardInput.Close();}
            await p.WaitForExitAsync(timeout.Token);
            await stderr;return(p.ExitCode,await stdout);
        }catch{try{if(!p.HasExited)p.Kill(true);}catch{}throw;}
    }
    internal static async Task<string> Send(string queue,CancellationToken cancel){
        var dirs=Pending(queue);if(dirs.Length==0)return "No pending sessions";
        var repo=TelemetrySession.Repository;
        var check=await Gh(new[]{"api","--hostname","github.com","repos/"+repo},null,cancel);
        if(check.Code!=0)return "Setup required: install GitHub CLI, sign in and create the private telemetry repository.";
        using var json=JsonDocument.Parse(check.Output);
        if(!json.RootElement.TryGetProperty("private",out var privacy)||privacy.ValueKind!=JsonValueKind.True)return "Upload blocked: destination must be private.";
        string branch=json.RootElement.GetProperty("default_branch").GetString()??"main";
        // One session per attempt; subsequent pending sessions are retried by Studio.
        var dir=dirs[0];string id=Path.GetFileName(dir);
        foreach(string file in UploadOrder(dir)){
            cancel.ThrowIfCancellationRequested();
            var bytes=await File.ReadAllBytesAsync(file,cancel);
            string name=Path.GetFileName(file),endpoint="repos/"+repo+"/contents/sessions/"+id+"/"+name;
            string body=JsonSerializer.Serialize(new{message="SplitFrame session "+id+" "+name,content=Convert.ToBase64String(bytes),branch});
            var put=await Gh(new[]{"api","--hostname","github.com","--method","PUT",endpoint,"--input","-"},body,cancel);
            if(put.Code!=0){
                // A previous attempt may have uploaded this exact immutable part.
                // Never overwrite a different file; manifest is committed only after all parts.
                var get=await Gh(new[]{"api","--hostname","github.com",endpoint+"?ref="+Uri.EscapeDataString(branch),"--jq",".sha"},null,cancel);
                if(get.Code!=0||!string.Equals(get.Output.Trim(),BlobSha(bytes),StringComparison.OrdinalIgnoreCase))return "Upload pending: GitHub rejected a part or network unavailable. Local evidence retained.";
            }
        }
        File.WriteAllText(Path.Combine(dir,".uploaded"),DateTimeOffset.UtcNow.ToString("O"));
        return "Session uploaded: "+id;
    }
}
