#!/usr/bin/env python3
"""Build a standalone dashboard with synthetic readings. Only the optional map uses the network."""
import json
from pathlib import Path
base = Path(__file__).resolve().parents[1]
html=(base/'web/index.html').read_text()
cfg=dict(alarmHour=7,alarmMinute=0,alarmEnabled=False,adminEnabled=False,ssid="Home", dhcp=True, admin="",ota="",ip="",mask="255.255.255.0",
         gateway="",dns="",ntp="pool.ntp.org",utc=240,zone=4,weather=True,key="",lat=53.20,lon=50.15,
         radius=10,limit=20,poll=150,temperatureMode=1,pin=[0,0,0],mqtt=True,controlEnabled=True,remoteReboot=False,base='home/espnixie-demo',host="broker.local",
         user="",password="",port=1883,active=0,hasAdmin=True,hasPass=True,hasKey=True,
         hasPassword=False,hasOta=False)
cfg['pass']=''
cfg['modes']=[dict(name=n,color=0xFFBB77,minus=255,brightness=100,light=True,blink=True,steps=[dict(source=i,seconds=sec,enabled=True) for i,sec in d])
   for n,d in zip(['Основной','Только часы','Все данные'],[[(0,7),(1,3),(0,7),(3,3)],[(0,7)],[(src,3 if src else 7) for i in range(1,9) for src in (0,i)]])]
cfg['feeds']=[dict(name=n,topic=t,field=f,ttl=300,decimals=0)
   for n,t,f in [('CO₂, ppm','home/room/air','co2'),('Мощность, Вт','home/power',''),('','',''),('','','')]]
places=[dict(id=101+i,name=name,km=km,lat=lat,lon=lon,values=[dict(v=v,age=a) for v in values])
   for i,(name,km,lat,lon,a,values) in enumerate([
     ('У набережной',1.8,53.215,50.14,81,[-7.8,91.1,770.4]),
     ('Городской парк',3.3,53.22,50.187,110,[-8.4,88,771]),
     ('Метеопост',5.1,53.158,50.178,38,[-9.2,90.2,769.9]),
     ('Вокзал',6.9,53.177,50.054,59,[-6.3,85.2,771.1])])]
status=dict(ip='192.0.2.130',network='online',rssi=-54,heap=28760,block=20160,uptime=358003,
            epoch=1798267015,utc=240,sync=1798266100,chip=123456,cpu=160,sketch=553000,flashId=0x1440EF,flash=1048576,otaSpace=475136,peak=2584,
            late=0,active=0,screen=0,probe=True,probeState=2,probeErrors=0,parasite=False,broker=True,reason=0,invalid=0,subErrors=0,http=200,
            api=0,duration=484,headerMs=472,bodyMs=12,bytes=3983,pollPeak=2530,pollLate=0,pollAge=49,goodAge=49,stations=len(places),
            values=[dict(v=-8.4,age=110,station=102),dict(v=91.1,age=81,station=101),
            dict(v=770.4,age=81,station=101),dict(v=23.1,age=4),dict(v=632,age=15),dict(v=96,age=32),{},{}])
body=json.dumps(dict(devices=[dict(id=v['id'], name=v['name'], lat=v['lat'], lng=v['lon'], distance=v['km'],
    sensors=[dict(type=j+1, value=x['v'], time=status['epoch']-x['age']) for j,x in enumerate(v['values'])])
    for v in places]),ensure_ascii=False,indent=2)
status['bytes']=len(body.encode())
response='HTTP 200\\r\\nContent-Type: application/json\\r\\nContent-Length: '+str(status['bytes'])+'\\r\\n\\r\\n'+body
fixture=json.dumps(dict(settings=cfg,status=status,stations=places),ensure_ascii=False)
mock="""<script>
const demo="""+fixture+""";
let began=Date.now(), initialEpoch=demo.status.epoch;
demo.status.timeSource='ntp';
if(location.hash==='#ap'){
 Object.assign(demo.settings,{ssid:'',hasPass:false,hasAdmin:false});
 Object.assign(demo.status,{network:'ap',ip:'192.168.4.1',sync:0,timeSource:'waiting'});
 initialEpoch=0;
}
function demoOffset(zone,utc,epoch){
 if(zone<14)return zone===0?utc:zone===1?0:zone*60;
 const city=['Europe/London','Europe/Berlin','America/New_York','America/Chicago','America/Denver','America/Los_Angeles'][zone-14];
 const parts=Object.fromEntries(new Intl.DateTimeFormat('en-GB',{timeZone:city,year:'numeric',month:'2-digit',
 day:'2-digit',hour:'2-digit',minute:'2-digit',second:'2-digit',hourCycle:'h23'}).formatToParts(new Date(epoch*1000)).map(x=>[x.type,+x.value]));
 return (Date.UTC(parts.year,parts.month-1,parts.day,parts.hour,parts.minute,parts.second)/1000-epoch)/60;
}
const rawDemo=URL.createObjectURL(new Blob(["""+json.dumps(response)+"""],{type:'text/plain;charset=utf-8'}));
document.addEventListener('click',e=>{if(e.target.id==='raw')e.target.href=rawDemo},true);
let live={mode:'auto',running:false,paused:false},since=0,held=0,countdown=0;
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
 return {...live,screen,digits,dots,negative,signal:screen===10,alarmEnabled:c.alarmEnabled,alarmHour:c.alarmHour,alarmMinute:c.alarmMinute}
}
window.fetch=async (url,options)=>{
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
    if(cmd==='schedule'){
      demo.settings.alarmEnabled=v!=='off';
      if(v!=='off')[demo.settings.alarmHour,demo.settings.alarmMinute]=v.split(':').map(Number);
    }else if(cmd==='stopwatch'&&v==='pause'){held=Date.now()-since;live.paused=true;}
    else if(cmd==='stopwatch'&&v==='resume'){since=Date.now()-held;live.paused=false;}
    else{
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
   for (const secret of ['admin','key','password','pass','ota']) demo.settings[secret]='';
  } else if(key==='light'){
   demo.settings.active=payload.active;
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
   if(i===0&&!c.pin[0]&&c.temperatureMode>=2) {
    const readings=demo.stations.map(s=>s.values[0]).sort((a,b)=>a.v-b.v);
    const used=c.temperatureMode===3&&readings.length>=3 ? readings.slice(1,-1):readings;
    s.values[0]=c.weather?{v:Math.round(used.reduce((n,r)=>n+r.v*10,0)/used.length)/10,
     age:Math.max(...readings.map(t=>t.age)),temperatureMode:c.temperatureMode}:{};
    continue;
   }
   const id=c.pin[i]||(i===0&&c.temperatureMode===1?102:101);
   const v=demo.stations.find(t=>t.id===id);
   if(v)s.values[i]=c.weather?{...v.values[i],station:id}:{};
  }
 }
 return Response.json(demo[key])
}
</script>"""
html=html.replace('<script>',mock+'<script>',1)
html=html.replace('<div id="notice"></div>','<div id="notice"><div class="notice">Демонстрация · Пример данных. Настройки действуют только на этой странице. Не вводите свои пароли.</div></div>')
(base/'build').mkdir(exist_ok=True)
(base/'build/ESPNixie-demo.html').write_text(html)
