using SplitFrameStudio;
var dir=Path.Combine(Path.GetTempPath(),"splitframe-test-"+Guid.NewGuid().ToString("N"));Directory.CreateDirectory(dir);
try{
 var raw=Path.Combine(dir,"pm.csv");var trace=Path.Combine(dir,"trace.csv");
 File.WriteAllText(raw,"ProcessID,SwapChainAddress,Dropped,QPCTime,msUntilDisplayed,msBetweenDisplayChange,msBetweenPresents\n2,A,0,101,10,25,25\n2,A,0,201,10,25,25\n2,A,1,301,0,0,25\n2,A,0,401,10,25,25\n2,A,0,999,10,25,25\n1,B,0,101,10,50,50\n");
 File.WriteAllText(trace,"pid,present_id,source_id,kind,qpc_begin,qpc_end,accepted,hresult,marker\n2,1,1,real,100,105,1,0,0\n2,2,2,midpoint,200,205,1,0,0\n2,3,2,midpoint,300,305,1,0,0\n2,4,2,repeat,400,405,1,0,0\n");
 File.WriteAllText(trace+".content.csv","present_id,pixels,different_prev,different_next,confident_pixels,motion_pixels,blend_fallback\n2,100,75,60,50,100,0\n3,100,60,75,90,100,0\n");
 DisplayEvidence.Correlation? evidence=null;
 var s=DisplayEvidence.Analyze(raw,trace,2,1,correlate:c=>evidence=c);
 if(evidence==null||evidence.Matched!=4||evidence.MidpointShown!=1||evidence.MidpointDropped!=1)throw new Exception("Correlation evidence missing");
 if(!s.Contains("4/5")||!s.Contains("1 real, 1 midpoint submissions, 1 byte-identical source repeats")||!s.Contains("1 correlated midpoint drops")||!s.Contains("40.0 FPS")||!s.Contains("endpoint: 1/1")||!s.Contains("50.0%"))throw new Exception(s);
 File.AppendAllText(raw,"2,C,0,502,10,25,25\n");
 s=DisplayEvidence.Analyze(raw,trace,2,1);
 if(!s.Contains("Midpoint correlation unavailable"))throw new Exception(s);
 Console.WriteLine("Display evidence fixture passed.");
}finally{Directory.Delete(dir,true);}
