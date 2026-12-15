using System.Globalization;
using Microsoft.VisualBasic.FileIO;
namespace SplitFrameStudio;

internal static class DisplayEvidence
{
    record Present(long Qpc,string Chain,bool Dropped,double Until,double Delta,double PresentDelta);
    record Trace(long Start,long End,long Id,string Kind,bool Accepted);
    internal sealed record Correlation(int Rows,int Matched,int MidpointShown,int MidpointDropped,int RealShown,int RepeatShown,int ContentShown,int ContentUnique);
    static IEnumerable<Dictionary<string,string>> Read(string path)
    {
        using var stream=new FileStream(path,FileMode.Open,FileAccess.Read,FileShare.ReadWrite);
        using var reader=new TextFieldParser(stream){TextFieldType=FieldType.Delimited,HasFieldsEnclosedInQuotes=true};
        reader.SetDelimiters(",");
        var headers=reader.ReadFields()??throw new InvalidDataException("Empty CSV.");
        while(!reader.EndOfData){
            var values=reader.ReadFields();if(values==null||values.Length!=headers.Length)throw new InvalidDataException("Incomplete CSV row.");
            var row=new Dictionary<string,string>(StringComparer.OrdinalIgnoreCase);
            for(int i=0;i<headers.Length;i++)row.Add(headers[i],values[i]);
            yield return row;
        }
    }
    static string Field(Dictionary<string,string> r,string name)=>r.TryGetValue(name,out var v)?v:throw new InvalidDataException("Missing column "+name);
    static long Long(Dictionary<string,string> r,string name)=>long.Parse(Field(r,name),CultureInfo.InvariantCulture);
    static double Num(Dictionary<string,string> r,string name)=>double.TryParse(Field(r,name),NumberStyles.Float,CultureInfo.InvariantCulture,out var n)&&double.IsFinite(n)?n:double.NaN;
    static bool Displayed(Present p)=>!p.Dropped&&p.Until>0;
    static string Rate(IEnumerable<double> samples){
        var a=samples.Where(x=>double.IsFinite(x)&&x>0).ToArray();
        return a.Length<3?"unavailable":(1000/a.Average()).ToString("0.0",CultureInfo.InvariantCulture)+" FPS ("+a.Length+" intervals)";
    }
    static string Ms(double[] a)=>a.Length==0?"unavailable":a.OrderBy(x=>x).ElementAt((int)Math.Ceiling(a.Length*.95)-1).ToString("0.0",CultureInfo.InvariantCulture)+" ms";
    public static string Analyze(string raw,string trace,int miragePid,int gamePid,Action<string,double,double,double,int>? record=null,Action<Correlation>? correlate=null)
    {
        var map=new Dictionary<int,List<Present>>{{miragePid,new()},{gamePid,new()}};
        foreach(var row in Read(raw)){
            int pid=checked((int)Long(row,"ProcessID"));if(!map.TryGetValue(pid,out var list))continue;
            string d=Field(row,"Dropped");if(d!="0"&&d!="1")throw new InvalidDataException("Unknown Dropped value.");
            list.Add(new(Long(row,"QPCTime"),Field(row,"SwapChainAddress"),d=="1",Num(row,"msUntilDisplayed"),Num(row,"msBetweenDisplayChange"),Num(row,"msBetweenPresents")));
        }
        var rows=new List<string>{"ETW display verification (not optical scanout; completed capture)"};
        foreach(int pid in new[]{gamePid,miragePid}){
            var group=map[pid];string label=pid==miragePid?"Mirage":"Game";
            if(group.Count==0){rows.Add(label+": unavailable — no ETW rows for target PID.");continue;}
            var chains=group.GroupBy(p=>p.Chain).ToArray();
            if(chains.Length!=1){rows.Add(label+": multiple swap chains; no aggregate FPS reported.");}
            foreach(var chain in chains){
                var p=chain.ToArray();var shown=p.Where(Displayed).ToArray();
                var delta=shown.Select(x=>x.Delta).Where(x=>double.IsFinite(x)&&x>0).ToArray();
                if(chains.Length==1&&delta.Length>=3)
                    record?.Invoke(label,1000.0/delta.Average(),delta.OrderBy(x=>x).ElementAt((int)Math.Ceiling(delta.Length*.95)-1),delta.OrderBy(x=>x).ElementAt((int)Math.Ceiling(delta.Length*.99)-1),delta.Length);
                rows.Add(label+" "+chain.Key+": presented "+Rate(p.Select(x=>x.PresentDelta))+", displayed "+Rate(delta)+", display P95 interval "+Ms(delta)+", display P99 interval "+(delta.Length==0?"unavailable":delta.OrderBy(x=>x).ElementAt((int)Math.Ceiling(delta.Length*.99)-1).ToString("0.0",CultureInfo.InvariantCulture)+" ms")+", present-to-display P95 "+Ms(shown.Select(x=>x.Until).ToArray())+", ETW dropped "+p.Count(x=>x.Dropped)+"/"+p.Length+", unknown display "+p.Count(x=>!x.Dropped&&!Displayed(x)));
            }
        }
        var mirage=map[miragePid];
        if(mirage.Count==0||mirage.Select(p=>p.Chain).Distinct().Count()!=1){rows.Add("Midpoint correlation unavailable — expected a single Mirage swap chain.");return string.Join(Environment.NewLine,rows);}
        var attempts=Read(trace).Where(r=>Long(r,"pid")==miragePid).Select(r=>new Trace(Long(r,"qpc_begin"),Long(r,"qpc_end"),Long(r,"present_id"),Field(r,"kind"),Field(r,"accepted")=="1")).OrderBy(t=>t.Start).ToArray();
        if(attempts.Length==0){rows.Add("Midpoint correlation unavailable — empty trace.");return string.Join(Environment.NewLine,rows);}
        var sampled=new Dictionary<long,(long Pixels,long Prev,long Next,long Confident,long MotionPixels)>();
        var contentPath=trace+".content.csv";
        if(File.Exists(contentPath))foreach(var row in Read(contentPath)){
            var id=Long(row,"present_id");var pixels=Long(row,"pixels");var prev=Long(row,"different_prev");var next=Long(row,"different_next");
            if(pixels<0||prev<0||next<0||prev>pixels||next>pixels)throw new InvalidDataException("Invalid content evidence.");
            long confident=-1,motionPixels=-1;
            if(row.ContainsKey("confident_pixels")&&row.ContainsKey("motion_pixels")){
                confident=Long(row,"confident_pixels");motionPixels=Long(row,"motion_pixels");
                if(confident<0||motionPixels<=0||confident>motionPixels)throw new InvalidDataException("Invalid confidence evidence.");
            }
            sampled.Add(id,(pixels,prev,next,confident,motionPixels));
        }
        var used=new HashSet<long>();int index=0,matched=0,ambiguous=0,midpointShown=0,midpointDropped=0,realShown=0,repeatShown=0,contentShown=0,contentUnique=0,endpointIdentical=0;
        long confidentTotal=0,motionTotal=0;
        foreach(var p in mirage.OrderBy(x=>x.Qpc)){
            while(index<attempts.Length&&attempts[index].End<p.Qpc)index++;
            if(index>=attempts.Length||attempts[index].Start>p.Qpc){ambiguous++;continue;}
            var t=attempts[index];
            if((index+1<attempts.Length&&attempts[index+1].Start<=p.Qpc)||!t.Accepted||!used.Add(t.Id)){ambiguous++;continue;}
            matched++;
            if(t.Kind=="midpoint"){
                if(Displayed(p)){
                    midpointShown++;
                    if(sampled.TryGetValue(t.Id,out var sample)&&sample.Pixels>0){
                        contentShown++;
                        // Report a descriptive 1% non-marker RGB difference from each endpoint.
                        if(sample.Prev*100>=sample.Pixels&&sample.Next*100>=sample.Pixels)contentUnique++;
                        if(sample.Prev==0||sample.Next==0)endpointIdentical++;
                        if(sample.MotionPixels>0){confidentTotal+=sample.Confident;motionTotal+=sample.MotionPixels;}
                    }
                }else if(p.Dropped)midpointDropped++;
            }
            else if(Displayed(p)){if(t.Kind=="repeat")repeatShown++;else if(t.Kind=="real")realShown++;}
        }
        correlate?.Invoke(new(mirage.Count,matched,midpointShown,midpointDropped,realShown,repeatShown,contentShown,contentUnique));
        rows.Add("QPC correlation: "+matched+"/"+mirage.Count+" ETW rows uniquely matched to accepted Mirage calls; "+ambiguous+" unmatched/ambiguous.");
        rows.Add("ETW-displayed correlated frames: "+realShown+" real, "+midpointShown+" midpoint submissions, "+repeatShown+" byte-identical source repeats; "+midpointDropped+" correlated midpoint drops.");
        rows.Add(contentShown==0?"Displayed midpoint content sampling unavailable — no sampled midpoint correlated with display.":"Displayed sampled midpoints with >=1% RGB pixels different from each endpoint: "+contentUnique+"/"+contentShown+" (marker region excluded).");
        if(contentShown>0)rows.Add("Displayed sampled midpoints identical to an endpoint: "+endpointIdentical+"/"+contentShown+".");
        if(motionTotal>0)rows.Add("Motion-confidence coverage of correlated samples: "+(100.0*confidentTotal/motionTotal).ToString("0.0",CultureInfo.InvariantCulture)+"% (remaining pixels use endpoint or optional blend fallback).");
        rows.Add("An intermediate submission may contain fallback pixels. Content samples are taken before optional FG upscaling/sharpening; differences do not establish correct motion or physical monitor scanout.");
        return string.Join(Environment.NewLine,rows);
    }
}
