const fs=require('fs'),vm=require('vm'),assert=require('assert');
const html=fs.readFileSync(__dirname+'/Studio.html','utf8');
const script=html.match(/<script>([\s\S]*?)<\/script>/)[1];
const elements=new Map(),sent=[];
function el(id){if(!elements.has(id))elements.set(id,{innerHTML:'',textContent:'',value:'',selectedIndex:0,classList:{remove(){},add(){}},showModal(){},close(){},matches(){return false}});return elements.get(id)}
let listener;
const sandbox={document:{getElementById:el},window:{chrome:{webview:{postMessage:m=>sent.push(m),addEventListener:(_,fn)=>listener=fn}}},setTimeout(){},clearTimeout(){},confirm:()=>true};
vm.createContext(sandbox);vm.runInContext(script,sandbox);
assert.strictEqual(sent[0].action,'ready');
const state={games:[{name:'Azimuth <test>',exe:'C:\\Games\\Azimuth.exe',quality:0,transferHeight:720}],selected:0,
adapters:[{index:0,label:'Radeon',identity:'AMD',outputs:[]},{index:1,label:'GeForce',identity:'NV',outputs:['DISPLAY1']}],windows:[{title:'FH2',exe:'C:\\Games\\Azimuth.exe',handle:42}],
metric:[24,24,48,0,0,0,12,20,80,5,40,50,30,36,5,6,6,1,1,0.5,2,0,1280,720,24,24],captureHistory:[20,24],presentHistory:[40,48],hardware:'actual GPU',log:'test',running:true,diagnostic:false,sourceIndex:0,fgIndex:1};
listener({data:{type:'state',force:true,state}});
assert(el('content').innerHTML.includes('48.0'));assert(el('content').innerHTML.includes('Verified displayed FPS'));assert(el('content').innerHTML.includes('Not measured yet'));assert(el('content').innerHTML.includes('2.00×'));assert(el('content').innerHTML.includes('Azimuth &lt;test&gt;'));assert(el('content').innerHTML.includes('No large stage loss detected'));
listener({data:{type:'state',force:true,state:{...state,verifiedDisplayedFps:36.2,verifiedDisplayAt:'12:34:56'}}});assert(el('content').innerHTML.includes('36.2'));assert(el('content').innerHTML.includes('20s ETW sample'));listener({data:{type:'state',force:true,state}});assert(!el('content').innerHTML.includes('36.2'));
let zero={...state,metric:state.metric.slice()};zero.metric[1]=0;listener({data:{type:'state',force:true,state:zero}});assert(el('content').innerHTML.includes('No accepted midpoint Present calls'));listener({data:{type:'state',force:true,state}});
let slow={...state,metric:state.metric.slice()};slow.metric[0]=5;slow.metric[24]=16;slow.metric[25]=15;listener({data:{type:'state',force:true,state:slow}});assert(el('content').innerHTML.includes('FG-side backlog'));listener({data:{type:'state',force:true,state}});
for(const p of ['Games','Frame Generation','Hardware','Settings','Dashboard']){
  vm.runInContext('go('+JSON.stringify(p)+')',sandbox);assert(el('content').innerHTML.includes(p));
}
vm.runInContext("go('Frame Generation')",sandbox);assert(el('content').innerHTML.includes('Stats panel configuration'));assert(el('content').innerHTML.includes('Automatic · over the game on one monitor'));assert(el('content').innerHTML.includes('Auto · off, 2× or 3×'));assert(el('content').innerHTML.includes('FG output height'));assert(el('content').innerHTML.includes('FG enhancements'));assert(el('content').innerHTML.includes('HUD opacity'));vm.runInContext("go('Dashboard');change('transferHeight','540');send('start')",sandbox);assert.strictEqual(sent.at(-2).value,'540');assert.strictEqual(sent.at(-1).action,'start');
listener({data:{type:'state',force:true,state:{...state,running:false,telemetryFrozen:true,lastSessionGame:'Azimuth <test>',lastSampleAt:'12:34:56',activeSourceIndex:0,activeFgIndex:1}}});
assert(el('content').innerHTML.includes('48.0'));assert(el('content').innerHTML.includes('STOPPED · LAST SESSION'));assert(el('content').innerHTML.includes('Not live'));assert(el('content').innerHTML.includes('12:34:56'));assert(el('content').innerHTML.includes('Source-ready 24.0'));
listener({data:{type:'state',force:true,state:{...state,running:true,telemetryFrozen:false,metric:[],captureHistory:[],presentHistory:[]}}});assert(!el('content').innerHTML.includes('48.0'));
vm.runInContext("go('Settings')",sandbox);assert(el('content').innerHTML.includes('Automatic session telemetry'));assert(el('content').innerHTML.includes('Set up GitHub'));vm.runInContext("change('telemetryUpload','true');send('telemetrySetup');send('telemetryRetry')",sandbox);assert.strictEqual(sent.at(-3).key,'telemetryUpload');assert.strictEqual(sent.at(-2).action,'telemetrySetup');assert.strictEqual(sent.at(-1).action,'telemetryRetry');
console.log('Studio HTML: five pages, bridge actions, escaped data, and retained stopped telemetry / new-session reset passed.');
