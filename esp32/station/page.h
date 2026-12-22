#pragma once
const char PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="it"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Sparky Station</title>
<style>
*{box-sizing:border-box}
body{margin:0;background:#0c0c28;color:#eef;font:16px system-ui,sans-serif}
main{max-width:480px;margin:auto;padding:18px 16px 44px}
h1{margin:0 0 2px;font-size:24px;color:#46e6ff}
h2{font-size:16px;margin:24px 0 10px;color:#9aa0d0}
p{margin:4px 0;color:#b9bbe0;line-height:1.4}
.g{display:grid;grid-template-columns:repeat(auto-fit,minmax(90px,1fr));gap:8px}
button,input{font:inherit;min-height:46px;border-radius:12px;border:1px solid #46467c;background:#1c1c48;color:#eef;padding:8px 12px;width:100%}
button{cursor:pointer}button:active{background:#33337a}
button.on{background:#46e6ff;border-color:#46e6ff;color:#0c0c28;font-weight:600}
button.big{min-height:70px;font-size:20px;background:#ff5a8c;border-color:#ff5a8c;color:#1a0010;font-weight:700}
:focus-visible{outline:3px solid #ffd750;outline-offset:2px}
label{display:grid;gap:4px;color:#b9bbe0;font-size:14px}
form{display:grid;gap:8px}
.card{background:#1a1a42;border:1px solid #2e2e5c;border-radius:12px;padding:10px 12px}
.card .k{font-size:12px;color:#8a90c0}.card .v{font-size:20px;font-weight:600;margin-top:2px}
canvas{width:100%;height:96px;background:#14143a;border-radius:12px;display:block}
table{width:100%;border-collapse:collapse;font-size:14px}
td{padding:6px 4px;border-top:1px solid #2a2a52}td.d{text-align:right;color:#ff9db5}
.c{display:flex;align-items:center;gap:10px;min-height:46px}.c input{width:22px;min-height:22px}
input[type=range]{padding:0}
#say{position:fixed;left:16px;right:16px;bottom:16px;max-width:448px;margin:auto;background:#ffd750;color:#221a00;border-radius:12px;padding:12px 16px}
#say:empty{display:none}
small{color:#7a80b0}
</style></head><body><main>
<h1>Sparky Station</h1><p id="sub" role="status">Mi collego…</p>
<h2>App</h2><div class="g" id="apps"></div>
<p><button id="menu">↩ Torna al menu</button></p>
<h2>Umore di Sparky</h2><div class="g" id="moods"></div>
<h2>Messaggio sullo schermo</h2>
<form id="fm"><label>Testo che scorre<input id="msg" maxlength="120" autocomplete="off" required></label><button>Invia</button></form>
<h2>Gioco</h2><p>Record: <b id="rec">0</b></p><button class="big" id="jump">SALTA</button>
<h2>Monitor Internet</h2>
<div id="big" class="card"><b id="word" style="font-size:22px">—</b> <span id="det"></span></div>
<canvas id="cv" width="468" height="96"></canvas>
<div class="g" style="margin-top:8px">
<div class="card"><div class="k">Tempo attivo</div><div class="v" id="up">—</div></div>
<div class="card"><div class="k">Cadute</div><div class="v" id="out">—</div></div>
<div class="card"><div class="k">Offline totale</div><div class="v" id="dt">—</div></div>
<div class="card"><div class="k">Segnale</div><div class="v" id="rssi">—</div></div>
</div>
<table id="log"><tbody></tbody></table>
<p><button id="reset">Azzera i numeri del monitor</button></p>
<h2>Impostazioni</h2>
<form id="fc"><label>Città per il meteo<input id="city" maxlength="60"></label><button>Salva città</button></form>
<label style="margin-top:8px">Luminosità<input type="range" id="bri" min="10" max="255"></label>
<h2>Wi-Fi</h2><p id="net"></p>
<form id="fw"><label>Rete (2,4 GHz)<input id="ssid" maxlength="32" autocapitalize="none" autocomplete="off" required></label>
<label>Password<input id="pass" type="password" maxlength="63" autocomplete="off"></label>
<label class="c"><input type="checkbox" onchange="pass.type=this.checked?'text':'password'">Mostra password</label>
<button>Collega</button></form>
<h2>Vedere da fuori casa (Telegram)</h2>
<p id="tg">—</p>
<p><small>1. Su Telegram apri <b>@BotFather</b>, invia <b>/newbot</b>. 2. Incolla qui il token. 3. Scrivi un messaggio al tuo bot: chi scrive per primo diventa il proprietario. Poi, da ovunque: <b>/stato</b>, <b>/foto</b>, <b>/aiuto</b>.</small></p>
<form id="ft"><label>Codice del bot (token)<input id="tok" maxlength="60" autocomplete="off" placeholder="123456:AbC-def..."></label><button>Salva token</button></form>
<p><button id="tgoff" hidden>Scollega Telegram</button></p>
</main><div id="say" role="alert"></div>
<script>
const $=i=>document.getElementById(i);
const APPS=['Sparky','Orologio','Meteo','Gioco','Monitor','Wi-Fi'],M=['Felice','Curioso','Sorpreso','Assonnato','Innamorato'];
const WORDS=['🟢 ONLINE','🟡 Solo rete locale','🔴 OFFLINE'];
let first=true,tm;
function say(t){$('say').textContent=t;clearTimeout(tm);tm=setTimeout(()=>$('say').textContent='',3500)}
function dur(s){if(s<60)return s+'s';if(s<3600)return Math.floor(s/60)+'m '+(s%60)+'s';return Math.floor(s/3600)+'h '+Math.floor(s%3600/60)+'m'}
function hhmm(e){if(!e)return'--:--';return new Date(e*1000).toLocaleTimeString('it-IT',{hour:'2-digit',minute:'2-digit'})}
async function send(o,ok){try{const r=await fetch('/api/cmd',{method:'POST',headers:{'X-Sparky':'1'},body:new URLSearchParams(o)});if(!r.ok)throw 0;if(ok)say(ok);load();return 1}catch(e){say('La scheda non risponde.');return 0}}
APPS.forEach((n,i)=>{const b=document.createElement('button');b.textContent=n;b.onclick=()=>send({app:i});$('apps').append(b)});
M.forEach((n,i)=>{const b=document.createElement('button');b.textContent=n;b.onclick=()=>send({mood:i});$('moods').append(b)});
$('menu').onclick=()=>send({app:-1});
$('fm').onsubmit=async e=>{e.preventDefault();if(await send({msg:$('msg').value},'Messaggio inviato'))$('msg').value=''};
$('jump').onclick=()=>send({jump:1});
$('reset').onclick=()=>{if(confirm('Azzero i numeri del monitor?'))send({reset:1},'Azzerato')};
$('fc').onsubmit=e=>{e.preventDefault();send({city:$('city').value},'Città salvata')};
$('bri').onchange=e=>send({bright:e.target.value});
$('fw').onsubmit=async e=>{e.preventDefault();if(await send({ssid:$('ssid').value,pass:$('pass').value},'Provo a collegarmi…'))$('pass').value=''};
$('ft').onsubmit=async e=>{e.preventDefault();if(await send({tgtoken:$('tok').value},'Token salvato: ora scrivi al bot'))$('tok').value=''};
$('tgoff').onclick=()=>{if(confirm('Scollego Telegram?'))send({tgforget:1},'Telegram scollegato')};
function graph(h){const c=$('cv'),x=c.getContext('2d'),W=c.width,H=c.height;x.clearRect(0,0,W,H);if(!h.length)return;
 let mx=60;for(const v of h)if(v>mx)mx=v;mx=Math.ceil(mx/20)*20;const bw=W/h.length;
 for(let i=0;i<h.length;i++){const v=h[i],bx=i*bw;
  if(v===-2){x.fillStyle='#ff5a7a';x.fillRect(bx,0,Math.max(1,bw-.5),H)}
  else if(v===-1){x.fillStyle='#ffce4d';x.fillRect(bx,0,Math.max(1,bw-.5),H)}
  else if(v>=0){const bh=Math.max(1,v/mx*H);x.fillStyle=v<80?'#54e39b':v<200?'#ffd750':'#ff9d5a';x.fillRect(bx,H-bh,Math.max(1,bw-.5),bh)}}}
async function load(){try{const s=await(await fetch('/api/state')).json();
 $('sub').textContent=s.inmenu?'Sei nel menu':'App aperta: '+APPS[s.app];
 [...$('apps').children].forEach((b,i)=>b.classList.toggle('on',!s.inmenu&&i==s.app));
 [...$('moods').children].forEach((b,i)=>b.classList.toggle('on',i==s.mood));
 $('rec').textContent=s.record;
 $('word').textContent=WORDS[s.mstate];$('det').textContent=s.mstate==0?s.ms+' ms':s.curdown?('caduto da '+dur(s.curdown)):'';
 $('up').textContent=s.checks?s.up.toFixed(1)+'%':'—';$('out').textContent=s.outages;
 $('dt').textContent=dur(s.downtotal);$('rssi').textContent=s.rssi?s.rssi+' dBm':'—';
 graph(s.hist);
 $('log').innerHTML='<tbody>'+(s.log.length?s.log.slice().reverse().map(e=>'<tr><td>'+(e.ty==2?'📵 Wi-Fi':'🌐 Internet')+' · '+hhmm(e.t)+'</td><td class="d">'+dur(e.d)+'</td></tr>').join(''):'<tr><td>Nessuna caduta 🎉</td></tr>')+'</tbody>';
 $('net').textContent=s.connected?'Collegato a '+s.ssid+' · http://'+s.ip:s.joining?'Mi collego…':s.failed?'Non collegato: '+s.why:'Non collegato.';
 $('tg').textContent=!s.tgset?'Non configurato.':s.tgready?'✅ Collegato: ti rispondo su Telegram da ovunque.':'In attesa: scrivi un messaggio al tuo bot.';
 $('tgoff').hidden=!s.tgset;
 if(first){$('city').value=s.city;$('bri').value=s.bright;$('ssid').value=s.ssid;first=false}
}catch(e){$('sub').textContent='La scheda non risponde.'}}
load();setInterval(load,3000);
</script></body></html>)HTML";
