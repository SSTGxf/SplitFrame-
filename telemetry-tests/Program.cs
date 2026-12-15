using SplitFrameStudio;
using System.Text.Json;
static void Assert(bool test,string message){if(!test)throw new Exception(message);}
var root=Path.Combine(Path.GetTempPath(),"splitframe-telemetry-"+Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(root);
try{
    string trace=Path.Combine(root,"mirage-present.csv"),queue=Path.Combine(root,"queue");
    string row="123,456,789,midpoint,123456,123457,1,0,0";
    File.WriteAllLines(trace,new[]{"pid,present_id,source_id,kind,qpc_begin,qpc_end,accepted,hresult,marker"}.Concat(Enumerable.Repeat(row,30000)));
    File.WriteAllText(trace+".metrics.csv","elapsed_s,captured_fps\n1.0,18.0\n");
    var session=new TelemetrySession(trace,new{game="Azimuth.exe",mult=3});
    session.CaptureLine("PIPELINE captureFps=18");
    session.RecordError("Mirage HRESULT 0x887A0005: secret driver details");
    session.RecordError("Mirage: Source hidden or minimized. secret");
    session.RecordDisplay("Mirage",47.2,31.5,200);
    session.RecordDisplay("secret",100,1,5);
    session.CaptureLine("arbitrary secret message");
    session.CaptureLine("DELIVERY STATUS C:\\Users\\private");
    string dir=session.Finish(queue,0,"stopped")!;
    Assert(session.Finish(queue,0,"stopped")==null,"Session finalized twice");
    Assert(TelemetryUpload.Pending(queue).Length==1,"Pending queue");
    var order=TelemetryUpload.UploadOrder(dir);
    Assert(Path.GetFileName(order.Last())=="manifest.json","Manifest must be last");
    var chunks=Directory.GetFiles(dir,"present-*.csv");
    Assert(chunks.Length>1,"Long trace not chunked");
    Assert(chunks.All(p=>new FileInfo(p).Length<=TelemetrySession.ChunkBytes),"Oversize chunk");
    Assert(chunks.Sum(p=>File.ReadLines(p).Count()-1)==30000,"Lost trace rows");
    string log=File.ReadAllText(Directory.GetFiles(dir,"engine-*.txt").Single());
    Assert(log.Contains("hresult-887A0005")&&log.Contains("window-hidden")&&log.Contains("displayedFps=47.20"),"Diagnostic summaries");
    Assert(log.Contains("captureFps=18")&&!log.Contains("secret")&&!log.Contains("Users"),"Log filtering");
    Assert(TelemetryUpload.BlobSha(Array.Empty<byte>())=="e69de29bb2d1d6434b8b29ae775ad8c2e48c5391","Git blob SHA");
    using var manifest=JsonDocument.Parse(File.ReadAllText(order.Last()));
    Assert(manifest.RootElement.GetProperty("exitCode").GetInt32()==0,"Exit metadata");
    File.WriteAllText(Path.Combine(dir,".uploaded"),"done");
    Assert(TelemetryUpload.Pending(queue).Length==0,"Uploaded session remains pending");
    Console.WriteLine("Telemetry fixture: chunking, manifest-last order, safe log filtering, immutable hash, durable queue and idempotent finalization passed.");
}finally{Directory.Delete(root,true);}
