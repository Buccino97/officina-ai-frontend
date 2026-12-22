#pragma once
const char PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="it"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Sparky</title>
<style>
*{box-sizing:border-box}
body{margin:0;background:#0c0c28;color:#eef;font:16px system-ui,sans-serif}
main{max-width:460px;margin:auto;padding:20px 16px 48px}
h1{margin:0;font-size:28px;color:#46e6ff}
h2{font-size:17px;margin:28px 0 10px}
p{margin:4px 0;color:#b9bbe0;line-height:1.4}
.g{display:grid;grid-template-columns:repeat(auto-fit,minmax(100px,1fr));gap:8px}
button,input,select{font:inherit;min-height:46px;border-radius:12px;border:1px solid #46467c;background:#1c1c48;color:#eef;padding:8px 12px;width:100%}
button{cursor:pointer}
button:active{background:#33337a}
button.on{background:#46e6ff;border-color:#46e6ff;color:#0c0c28;font-weight:600}
button.big{min-height:84px;font-size:22px;background:#ff5a8c;border-color:#ff5a8c;color:#1a0010;font-weight:700;touch-action:manipulation}
:focus-visible{outline:3px solid #ffd750;outline-offset:2px}
form{display:grid;gap:8px}
label{display:grid;gap:4px;color:#b9bbe0;font-size:14px}
.c{display:flex;align-items:center;gap:10px;min-height:46px;font-size:16px}
.c input{width:22px;min-height:22px}
input[type=range]{padding:0}
#say{position:fixed;left:16px;right:16px;bottom:16px;max-width:428px;margin:auto;background:#ffd750;color:#221a00;border-radius:12px;padding:12px 16px}
#say:empty{display:none}
</style></head><body><main>
<h1>Sparky</h1><p id="st" role="status">Mi collego…</p>
<h2>Umore</h2><div class="g" id="moods"></div>
<h2>Schermata</h2><div class="g" id="screens"></div>
<label class="c"><input type="checkbox" id="auto">Alterna da solo faccia, ora e meteo</label>
<h2>Messaggio</h2>
<form id="fm"><label>Testo da far scorrere sullo schermo<input id="msg" maxlength="120" autocomplete="off" required></label><button>Invia a Sparky</button></form>
<h2>Gioco</h2><p>Record: <b id="rec">0</b></p><button class="big" id="jump">SALTA</button>
<h2>Luminosità</h2><input type="range" id="bri" min="10" max="255" aria-label="Luminosità">
<h2>Meteo</h2>
<form id="fc"><label>Città<input id="city" maxlength="60" required></label><button>Salva città</button></form>
<h2>Wi-Fi di casa</h2><p id="net"></p>
<form id="fw"><label>Rete (solo 2,4 GHz)<input id="ssid" list="nets" maxlength="32" autocapitalize="none" autocomplete="off" required></label><datalist id="nets"></datalist>
<button type="button" id="scan">Cerca reti</button><div class="g" id="found"></div>
<label>Password<input id="pass" type="password" maxlength="63" autocomplete="off" autocapitalize="none"></label><label class="c"><input type="checkbox" onchange="pass.type=this.checked?'text':'password'">Mostra password</label><button>Collega</button></form>
<p><button id="forget" hidden>Dimentica questa rete</button></p>
</main><div id="say" role="alert"></div>
<script>
const $=i=>document.getElementById(i),M=['Felice','Curioso','Sorpreso','Assonnato','Innamorato'],S=['Faccia','Ora','Meteo','Gioco','Wi-Fi'];
let first=true,tm;
function say(t){$('say').textContent=t;clearTimeout(tm);tm=setTimeout(()=>$('say').textContent='',3500)}
async function send(o,ok){
  try{const r=await fetch('/api/cmd',{method:'POST',headers:{'X-Sparky':'1'},body:new URLSearchParams(o)});
    if(!r.ok)throw 0;if(ok)say(ok);await load();return true}
  catch(e){say('Sparky non risponde. Controlla il Wi-Fi e riprova.');return false}}
function mk(box,names,key){names.forEach((n,i)=>{const b=document.createElement('button');b.textContent=n;b.onclick=()=>send({[key]:i});$(box).append(b)})}
mk('moods',M,'mood');mk('screens',S,'screen');
function mark(box,k){[...$(box).children].forEach((b,i)=>{b.classList.toggle('on',i==k);b.setAttribute('aria-pressed',i==k)})}
async function load(){
  try{const s=await(await fetch('/api/state')).json();
    mark('moods',s.mood);mark('screens',s.screen);$('auto').checked=s.auto;$('rec').textContent=s.record;
    $('st').textContent='È '+M[s.mood].toLowerCase()+(s.weather?' · '+s.city+' '+Math.round(s.temp)+'°':'');
    $('net').textContent=s.connected?'Collegato a '+s.ssid+'. Indirizzo: http://'+s.ip:s.joining?'Mi collego a '+s.ssid+'…':s.failed?'Non riesco a collegarmi a '+s.ssid+': '+s.why+'.':'Non ancora collegato: serve per ora e meteo.';
    $('forget').hidden=!s.ssid;
    if(first){$('bri').value=s.bright;$('city').value=s.city;$('ssid').value=s.ssid;first=false}
  }catch(e){$('st').textContent='Sparky non risponde.'}}
$('auto').onchange=e=>send({auto:e.target.checked?1:0});
$('bri').onchange=e=>send({bright:e.target.value});
$('jump').onclick=()=>send({jump:1});
$('fm').onsubmit=async e=>{e.preventDefault();if(await send({msg:$('msg').value},'Messaggio inviato'))$('msg').value=''};
$('fc').onsubmit=e=>{e.preventDefault();send({city:$('city').value},'Città salvata')};
$('fw').onsubmit=async e=>{e.preventDefault();if(await send({ssid:$('ssid').value,pass:$('pass').value},'Provo a collegarmi: guarda lo schermo di Sparky'))$('pass').value=''};
$('forget').onclick=()=>{if(confirm('Dimenticare la rete? Dovrai ricollegarti al Wi-Fi di Sparky.'))send({forget:1},'Rete dimenticata')};
$('scan').onclick=async()=>{const b=$('scan');b.disabled=true;b.textContent='Cerco…';
  try{let r;for(let i=0;i<12;i++){r=await(await fetch('/api/scan')).json();if(r.done)break;await new Promise(f=>setTimeout(f,1000))}
    $('found').replaceChildren(...(r.nets||[]).map(n=>{const x=document.createElement('button');x.type='button';x.textContent=n;x.onclick=()=>{$('ssid').value=n;$('pass').focus()};return x}));
    if(!(r.nets||[]).length)say('Nessuna rete trovata. Riprova o scrivi il nome.')
  }catch(e){say('Ricerca non riuscita. Riprova.')}
  b.disabled=false;b.textContent='Cerca reti'};
load();setInterval(load,4000);
</script></body></html>)HTML";
