#!/usr/bin/env python3
"""Build a standalone dashboard with synthetic readings. The optional map and catalog refresh use the network."""
import json
from pathlib import Path
base = Path(__file__).resolve().parents[1]
html=(base/'web/index.html').read_text()
cfg=dict(alarmHour=7,alarmMinute=0,alarmEnabled=False,adminEnabled=False,ssid="Home", dhcp=True, admin="",ota="",ip="",mask="255.255.255.0",
         gateway="",dns="",ntp="pool.ntp.org",utc=240,zone=4,weather=True,key="",lat=53.20,lon=50.15,
         radius=10,limit=20,poll=150,ugmsMode=2,ugmsHeight=100,ugmsPoll=10,ugmsTtl=90,pressureHours=3,
         weatherOrder=[54,"narodmon"],weatherChannels=[0,0,0],requiredSensor=1,temperatureMode=1,pin=[0,0,0],mqtt=True,controlEnabled=True,remoteReboot=False,base='home/espnixie-demo',host="broker.local",
         user="",password="",port=1883,active=0,hasAdmin=True,hasPass=True,hasKey=True,
         hasPassword=False,hasOta=False)
cfg['pass']=''
cfg['modes']=[dict(name=n,color=0xFFBB77,minus=255,brightness=100,light=True,blink=True,steps=[dict(source=i,seconds=sec,enabled=True) for i,sec in d])
   for n,d in zip(['Основной','Только часы','Все данные'],[[(0,7),(1,3),(0,7),(3,3)],[(0,7)],[(src,3 if src else 7) for i in range(1,9) for src in (0,i)]])]
cfg['feeds']=[dict(name=n,topic=t,field=f,ttl=300,decimals=0)
   for n,t,f in [('CO₂, ppm','home/room/air','co2'),('Мощность, Вт','home/power',''),('','',''),('','','')]]
places=[dict(id=101+i,name=name,km=km,lat=lat,lon=lon,values=[dict(v=v,age=a) if v is not None else {} for v in values])
   for i,(name,km,lat,lon,a,values) in enumerate([
     ('У набережной',1.8,53.215,50.14,81,[-7.8,91.1,770.4]),
     ('Городской парк',3.3,53.22,50.187,110,[-8.4,88,771]),
     ('Метеопост',5.1,53.158,50.178,38,[-9.2,None,769.9]),
     ('Вокзал',6.9,53.177,50.054,59,[-6.3,85.2,None]),
     ('Барометр',7.4,53.242,50.066,50,[None,None,770.5])])]
status=dict(ip='192.0.2.130',network='online',rssi=-54,heap=28760,block=20160,uptime=358003,
            wifiDrops=1,wifiGap=12,wifiReason=200,spiTimeouts=0,gradientHold=3010,pollScreen=0,
            epoch=1798267015,utc=240,sync=1798266100,chip=123456,cpu=160,sketch=553000,flashId=0x1440EF,flash=1048576,otaSpace=475136,peak=2584,
            late=0,active=0,screen=0,probe=True,probeState=2,probeErrors=0,parasite=False,broker=True,reason=0,invalid=0,subErrors=0,http=200,
            api=0,duration=484,headerMs=472,bodyMs=12,bytes=3983,pollPeak=2530,pollLate=0,pollAge=49,goodAge=49,stations=len(places),
            values=[dict(v=-8.4,age=110,station=102),dict(v=91.1,age=81,station=101),
            dict(v=770.4,age=81,station=101),dict(v=23.1,age=4),dict(v=632,age=15),dict(v=96,age=32),{},{}])
fixture=json.dumps(dict(settings=cfg,status=status,stations=places),ensure_ascii=False)
mock="""<script>
const demo="""+fixture+""";
let began=Date.now(), initialEpoch=demo.status.epoch;
demo.status.timeSource='ntp';
if(location.hash==='#ap'){
 Object.assign(demo.settings,{ssid:'',hasPass:false,hasAdmin:false});
 Object.assign(demo.status,{network:'ap',ip:'192.168.4.1',sync:0,timeSource:'waiting',wifiDrops:0,wifiGap:0,wifiReason:0,gradientHold:0});
 initialEpoch=0;
}
function demoOffset(zone,utc,epoch){
 if(zone<14)return zone===0?utc:zone===1?0:zone*60;
 const city=['Europe/London','Europe/Berlin','America/New_York','America/Chicago','America/Denver','America/Los_Angeles'][zone-14];
 const parts=Object.fromEntries(new Intl.DateTimeFormat('en-GB',{timeZone:city,year:'numeric',month:'2-digit',
 day:'2-digit',hour:'2-digit',minute:'2-digit',second:'2-digit',hourCycle:'h23'}).formatToParts(new Date(epoch*1000)).map(x=>[x.type,+x.value]));
 return (Date.UTC(parts.year,parts.month-1,parts.day,parts.hour,parts.minute,parts.second)/1000-epoch)/60;
}
const allStations=demo.stations;
let rawDemo;
function filterStations(){
 const {requiredSensor,limit}=demo.settings;
 demo.stations=!demo.settings.weather?[]:allStations.filter(t=>!requiredSensor||t.values[requiredSensor-1].v!=null).slice(0,limit);
 demo.status.stations=demo.stations.length;
 demo.status.weatherAt=(demo.status.weatherAt||0)+1;
 const devices=demo.stations.map(t=>({id:t.id,name:t.name,lat:t.lat,lng:t.lon,distance:t.km,
   sensors:t.values.flatMap((r,i)=>r.v==null?[]:[{type:i+1,value:r.v,time:demo.status.epoch-r.age}])}));
 const body=JSON.stringify({devices},null,2);
 demo.status.bytes=new TextEncoder().encode(body).length;
 const response='HTTP 200\\r\\nContent-Type: application/json\\r\\nContent-Length: '+demo.status.bytes+'\\r\\n\\r\\n'+body;
 if(rawDemo)URL.revokeObjectURL(rawDemo);
 rawDemo=URL.createObjectURL(new Blob([response],{type:'text/plain;charset=utf-8'}));
}
filterStations();
document.addEventListener('click',e=>{if(e.target.id==='raw')e.target.href=rawDemo},true);
let live={mode:'auto',running:false,paused:false},since=0,held=0,countdown=0,previewUntil=0;
const demoChange=h=>({3:1.6,6:-1.3,12:0.2})[h];
const gradientScale=h=>({6:[9,38],12:[17,70]})[h]||[5,20];
function gradientColors(base,delta,hours){
 const [onset,full]=gradientScale(hours),magnitude=Math.round(Math.abs(delta)*10);
 if(!(magnitude>=onset))return undefined;
 const strength=Math.min(100,40+Math.round((magnitude-onset)*60/(full-onset)));
 const target=delta>0?0x10ff42:0xff1608;
 return Array.from({length:6},(_,i)=>{
   const w=(delta>0?i+1:6-i)*strength;
   return [0,8,16].reduce((c,n)=>c|(Math.round((((base>>n)&255)*(600-w)+((target>>n)&255)*w)/600)<<n),0);
 });
}
function display(){
 const c=demo.settings,s=demo.status;
 const modes=['clock','t','h','p','i','mqtt1','mqtt2','mqtt3','mqtt4','number','alarm','stopwatch','timer'];
 let dt=Date.now()-since;
 if(live.mode==='timer'&&dt>=countdown){live.mode='alarm';since=Date.now();dt=0;}
 if((live.mode==='alarm'&&dt>=15000)||(live.mode==='number'&&dt>=5000))live.mode='auto';
 let screen=modes.indexOf(live.mode);
 if(screen<0){
   const steps=c.modes[c.active].steps.filter(x=>x.enabled&&(!x.source||s.values[x.source-1].v!=null));
   let t=Math.floor((Date.now()-began)/1000)%steps.reduce((a,x)=>a+x.seconds,0);
   screen=steps.find(x=>(t-=x.seconds)<0)?.source||0;
 }
 const profile=c.modes[c.active],remaining=previewUntil-Date.now();
 const preview=remaining>0 && profile.light && profile.brightness && s.values[2].v!=null ? (remaining>3000?1:-1) : 0;
 if(preview)screen=3;
 const delta=preview?preview*gradientScale(c.pressureHours)[1]/10:demoChange(c.pressureHours);
 const gradient=screen===3&&profile.light&&profile.brightness?gradientColors(profile.color,delta,c.pressureHours):undefined;
 const hms=n=>new Date(n).toISOString().slice(11,19).replaceAll(':','');
 let digits=hms((initialEpoch+s.utc*60)*1000+Date.now()-began),dots=42,negative=false;
 if(screen>0&&screen<=8){
   let v=s.values[screen-1].v, decimals=screen>4?c.feeds[screen-5].decimals:screen===2?0:1;
   const aligned=screen<=4||c.feeds[screen-5].field.split('.').pop()==='temperature';
   const magnitude=Math.abs(v).toFixed(decimals).replace('.','');
   const n=aligned&&decimals<=2&&magnitude.length<=4+decimals?2-decimals:0;
   digits=(magnitude+' '.repeat(n)).padStart(6);
   negative=v<0;dots=decimals?1<<(5-decimals-n):0;
 }
 if(screen===9){digits=live.number.padStart(6);dots=0;}
 if(screen===12){digits=hms(Math.ceil((countdown-dt)/1000)*1000);dots=10;}
 if(screen===11){let ms=live.paused?held:dt;digits=hms(ms).slice(2)+Math.floor(ms/100)%10+' ';dots=10;}
 return {...live,screen,digits,dots,negative,preview,gradient,signal:screen===10,alarmEnabled:c.alarmEnabled,alarmHour:c.alarmHour,alarmMinute:c.alarmMinute}
}
const remoteFetch=window.fetch.bind(window);
window.fetch=async (url,options)=>{
 if(url.startsWith('https://'))return remoteFetch(url, options);
 const key=url.split('/').pop();
 if(key==='signal'){
   if(options?.body){
     const {ssid}=JSON.parse(options.body);
     demo.signal={id:1,state:'done',current:demo.settings.ssid,rssi:-54,channel:1,found:true,ssid,targetRssi:-68,targetChannel:6};
     return Response.json({id:1,state:'running'});
   }
   return Response.json(demo.signal);
 }
 if(options?.body){
  const payload=JSON.parse(options.body);
  if(key==='control'){
    const {cmd,value:v}=payload;
    if(cmd==='trend'&&v==='test'){
      previewUntil=Date.now()+6000;
    }else if(cmd==='schedule'){
      demo.settings.alarmEnabled=v!=='off';
      if(v!=='off')[demo.settings.alarmHour,demo.settings.alarmMinute]=v.split(':').map(Number);
    }else if(cmd==='stopwatch'&&v==='pause'){held=Date.now()-since;live.paused=true;}
    else if(cmd==='stopwatch'&&v==='resume'){since=Date.now()-held;live.paused=false;}
    else{
      previewUntil=0;
      since=Date.now();live.running=cmd==='stopwatch'&&v==='start';live.paused=false;
      live.mode=cmd==='mode'?v: ['0','off','stop'].includes(v)&&cmd!=='number'?'auto':cmd;
      if(cmd==='timer')countdown=Number(v)*1000;
      if(cmd==='number')live.number=v;
    }
  }else if(key==='time'){
   const {zone,utc,local}=payload;
   let t=payload.epoch;
   if(local){
    t=[-86400,86400].map(d=>local-demoOffset(zone,utc,local+d)*60).find(v=>v+demoOffset(zone,utc,v)*60===local);
    if(!t)return new Response('',{status:422});
   }
   Object.assign(demo.settings,{zone,utc});
   Object.assign(demo.status,{timeSource:local?'manual':'browser',sync:0});
   began=Date.now();initialEpoch=t;
  } else if(key==='settings'){
   demo.settings=payload;
   if(!payload.weatherOrder) {
    payload.weatherOrder=payload.ugmsMode===1?[54,45]:payload.ugmsMode===2?[54]:payload.ugmsMode===3?[45]:[];
    if(payload.weather)payload.weatherOrder.push('narodmon');
    payload.weatherChannels=[0,0,0];
    payload.ugmsTtl=90;
   }
   payload.weather=payload.weatherOrder.includes('narodmon');
   filterStations();
   for (const secret of ['admin','key','password','pass','ota']) demo.settings[secret]='';
  } else if(key==='light'){
   demo.settings.active=payload.active;
   demo.settings.pressureHours=payload.pressureHours;
   delete payload.pressureHours;
   Object.assign(demo.settings.modes[payload.active],payload);
  }
  return Response.json({restart:false})
 }
 if(key==='display')return Response.json(display());
 if(key==='status'){
  const s=demo.status,c=demo.settings;
  s.active=c.active;
  s.epoch=initialEpoch?initialEpoch+Math.floor((Date.now()-began)/1000):0;\n  s.zone=c.zone;
  s.utc=demoOffset(c.zone,c.utc,s.epoch);
  for(let i=0;i<3;i++){
   const available=demo.stations.filter(t=>t.values[i].v!=null);
   if(!c.weather||!available.length){s.values[i]={};continue}
   if(i===0&&!c.pin[0]&&c.temperatureMode>=2) {
    const readings=available.map(t=>t.values[0]).sort((a,b)=>a.v-b.v);
    const used=c.temperatureMode===3&&readings.length>=3 ? readings.slice(1,-1):readings;
    s.values[0]={v:Math.round(used.reduce((n,r)=>n+r.v*10,0)/used.length)/10,
     age:Math.max(...readings.map(t=>t.age)),temperatureMode:c.temperatureMode};
    continue;
   }
   const second=i===0&&c.temperatureMode===1&&available.length>1;
   if(second)available.sort((a,b)=>a.values[0].v-b.values[0].v);
   const v=c.pin[i]?available.find(t=>t.id===c.pin[i]):available[second?1:0];
   s.values[i]=v?{...v.values[i],station:v.id}:{};
  }
  s.ugms=[];
  const primary=s.values.slice(0,3);
  const selected=[{},{},{}];
  for(const id of c.weatherOrder){
   let candidate;
   if(id==='narodmon')candidate=primary;
   else if(id==='mqtt')candidate=c.weatherChannels.map((n,i)=>{
     const v=s.values[n+3];
     if(!c.mqtt||!n||!c.feeds[n-1].topic||v.v==null||v.age>=c.feeds[n-1].ttl)return {};
     if(i===2 ? v.v<300||v.v>850 : v.v>100||v.v<(i?0:-100))return {};
     return {...v,mqtt:n};
   });
   else if(s.epoch){
    const [height,pa,temp,humidity,age]=id===45?[37,102660,-7.7,null,2040]:[136,101330,-7.9,83,840];
    const at=s.epoch-age;
    const p=Math.round(pa*0.075006168*Math.exp(-9.80665*(c.ugmsHeight-height)/(287.05*(temp+273.15))))/10;
    const values=age>=c.ugmsTtl*60?[{},{},{}]:[{v:temp,at},humidity==null?{}:{v:humidity,at},{v:p,at,pa}];
    s.ugms.push({id,values,http:200,error:0,duration:630,bytes:id===54?39707:12496,peak:2512,late:0,pollAge:56});
    candidate=values.map(v=>({ugms:id,v:v.v,age}));
   }
   if(candidate)candidate.forEach((v,i)=>{if(v.v!=null&&selected[i].v==null)selected[i]=v});
  }
  selected.forEach((v,i)=>s.values[i]=v);
  s.pressureHours=c.pressureHours;
  if(c.pressureHours&&s.values[2].v!=null)Object.assign(s.values[2],{delta:demoChange(c.pressureHours),span:c.pressureHours*60,points:c.pressureHours*6+1,trend:({3:2,6:3,12:1})[c.pressureHours]});
 }
 return Response.json(demo[key])
}
</script>"""
html=html.replace('<script>',mock+'<script>',1)
html=html.replace('<div id="notice"></div>','<div id="notice"><div class="notice">Демонстрация · Пример данных. Настройки действуют только на этой странице. Не вводите свои пароли.</div></div>')
(base/'build').mkdir(exist_ok=True)
(base/'build/ESPNixie-demo.html').write_text(html)
