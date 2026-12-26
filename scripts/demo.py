#!/usr/bin/env python3
"""Build a standalone dashboard with synthetic readings. Only the optional map uses the network."""
import json
from pathlib import Path
base = Path(__file__).resolve().parents[1]
html=(base/'web/index.html').read_text()
cfg=dict(ssid="Home", dhcp=True, admin="",ota="",ip="",mask="255.255.255.0",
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
            api=0,duration=484,bytes=3983,pollPeak=2530,pollLate=0,pollAge=49,goodAge=49,stations=len(places),
            values=[dict(v=-8.4,age=110,station=102),dict(v=91.1,age=81,station=101),
            dict(v=770.4,age=81,station=101),dict(v=23.1,age=4),dict(v=632,age=15),dict(v=96,age=32),{},{}])
body=json.dumps(dict(devices=[dict(id=v['id'], name=v['name'], lat=v['lat'], lon=v['lon'], distance=v['km'],
    sensors=[dict(type=j+1, value=x['v'], time=status['epoch']-x['age']) for j,x in enumerate(v['values'])])
    for v in places]),ensure_ascii=False,indent=2)
status['bytes']=len(body.encode())
response='HTTP 200\\r\\nContent-Type: application/json\\r\\nContent-Length: '+str(status['bytes'])+'\\r\\n\\r\\n'+body
fixture=json.dumps(dict(settings=cfg,status=status,stations=places),ensure_ascii=False)
mock="""<script>
const demo="""+fixture+""";
const began=Date.now();
const rawDemo=URL.createObjectURL(new Blob(["""+json.dumps(response)+"""],{type:'text/plain;charset=utf-8'}));
document.addEventListener('click',e=>{if(e.target.id==='raw')e.target.href=rawDemo},true);
window.fetch=async (url,options)=>{
 const key=url.split('/').pop();
 if(options?.body){
  const payload=JSON.parse(options.body);
  if(key==='settings'){
   demo.settings=payload;
   for (const secret of ['admin','key','password','pass','ota']) demo.settings[secret]='';
  } else if(key==='light'){
   demo.settings.active=payload.active;
   Object.assign(demo.settings.modes[payload.active],payload);
  }
  return Response.json({restart:false})
 }
 if(key==='status'){
  const s=demo.status,c=demo.settings;
  s.active=c.active;
  s.epoch=1798267015+Math.floor((Date.now()-began)/1000);
  s.utc=c.zone===0?c.utc:c.zone===1?0:c.zone<14?c.zone*60:[0,60,-300,-360,-420,-480][c.zone-14];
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
