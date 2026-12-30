/* Flight Tracker's three fields: what its plug-in (FlightTrackerComboBoxPlugin, not usable here) gave the page, as an
   object around each text field, with a list to choose from. An airline that isn't listed can be typed as its code. MIT. */
var twAirlines={
"AA":"American Airlines","AC":"Air Canada","AD":"Azul Brazilian Airlines","AF":"Air France","AI":"Air India","AK":"AirAsia","AM":"Aeromexico","AR":"Aerolineas Argentinas","AS":"Alaska Airlines","AT":"Royal Air Maroc",
"AV":"Avianca","AY":"Finnair","AZ":"ITA Airways","A3":"Aegean Airlines","BA":"British Airways","BG":"Biman Bangladesh Airlines","BI":"Royal Brunei Airlines","BR":"EVA Air","BT":"airBaltic","B6":"JetBlue Airways",
"CA":"Air China","CI":"China Airlines","CM":"Copa Airlines","CX":"Cathay Pacific","CZ":"China Southern Airlines","DE":"Condor","DL":"Delta Air Lines","DY":"Norwegian Air Shuttle","EI":"Aer Lingus","EK":"Emirates",
"ET":"Ethiopian Airlines","EW":"Eurowings","EY":"Etihad Airways","FI":"Icelandair","FJ":"Fiji Airways","FR":"Ryanair","F9":"Frontier Airlines","GA":"Garuda Indonesia","GF":"Gulf Air","G3":"Gol Linhas Aereas",
"G4":"Allegiant Air","HA":"Hawaiian Airlines","HU":"Hainan Airlines","HV":"Transavia","IB":"Iberia","JL":"Japan Airlines","JQ":"Jetstar Airways","JU":"Air Serbia","J2":"Azerbaijan Airlines","KE":"Korean Air",
"KL":"KLM Royal Dutch Airlines","KM":"KM Malta Airlines","KQ":"Kenya Airways","KU":"Kuwait Airways","LA":"LATAM Airlines","LG":"Luxair","LH":"Lufthansa","LO":"LOT Polish Airlines","LS":"Jet2","LX":"Swiss International Air Lines",
"LY":"El Al Israel Airlines","ME":"Middle East Airlines","MF":"Xiamen Airlines","MH":"Malaysia Airlines","MS":"EgyptAir","MU":"China Eastern Airlines","NH":"All Nippon Airways","NK":"Spirit Airlines","NZ":"Air New Zealand","OK":"Czech Airlines",
"OS":"Austrian Airlines","OU":"Croatia Airlines","OZ":"Asiana Airlines","PC":"Pegasus Airlines","PD":"Porter Airlines","PG":"Bangkok Airways","PK":"Pakistan International Airlines","PR":"Philippine Airlines","QF":"Qantas","QR":"Qatar Airways",
"RJ":"Royal Jordanian","RO":"TAROM","SA":"South African Airways","SK":"SAS Scandinavian Airlines","SN":"Brussels Airlines","SQ":"Singapore Airlines","SU":"Aeroflot","SV":"Saudia","SY":"Sun Country Airlines","S7":"S7 Airlines",
"TG":"Thai Airways","TK":"Turkish Airlines","TN":"Air Tahiti Nui","TP":"TAP Air Portugal","TS":"Air Transat","TU":"Tunisair","UA":"United Airlines","UL":"SriLankan Airlines","UX":"Air Europa","U2":"easyJet",
"VA":"Virgin Australia","VN":"Vietnam Airlines","VS":"Virgin Atlantic","VY":"Vueling Airlines","WF":"Wideroe","WN":"Southwest Airlines","WS":"WestJet","WY":"Oman Air","W6":"Wizz Air","XQ":"SunExpress","Y4":"Volaris","6E":"IndiGo"
};
var twComboLists={
    airline:{all:'All Airlines',code:/^[A-Z0-9]{2,3}$/,name:function(c){return twAirlines[c];},label:function(c){return twAirlines[c];}},
    airport:{all:'- - -',code:/^[A-Z0-9]{3}$/,name:function(c){return twAirports[c] && twAirports[c].name;},label:function(c){return c+' - '+twAirports[c].name;}}
};
function twComboCodes(kind){
    var l=twComboLists[kind],m;
    if(!l.codes){m=kind=='airline'?twAirlines:twAirports;l.codes=Object.keys(m).sort(function(a,b){var x=l.label(a),y=l.label(b);return x<y?-1:x>y?1:0;});l.codes.unshift('');}
    return l.codes;
}
function twComboCode(kind,text){      /* '' for all airlines, null for no airport and for what isn't one */
    var l=twComboLists[kind],t=String(text || '').replace(/^\s+|\s+$/g,''),codes,i,k;
    if(!t || t.toUpperCase()==l.all.toUpperCase())return kind=='airline'?'':null;
    k=t.toUpperCase();if(l.name(k))return k;
    codes=twComboCodes(kind);
    for(i=0;i<codes.length;i++)if(codes[i] && (l.label(codes[i])==t || l.name(codes[i]).toUpperCase()==k))return codes[i];
    return kind=='airline' && l.code.test(k)?k:null;
}
function TwCombo(input){
    var kind='airport',old,held='',open=false,list=document.createElement('datalist'),self=this;
    list.id='tw-'+input.id;document.body.appendChild(list);input.setAttribute('list',list.id);
    ['autocomplete','autocorrect','autocapitalize','spellcheck'].forEach(function(a){input.setAttribute(a,a=='spellcheck'?'false':'off');});
    held=input.value;
    function l(){return twComboLists[kind];}
    function put(text){held=text;if(open){input.value='';input.placeholder=text;}else input.value=text;old=self.selectedCode();}
    function show(code){put(code?(l().name(code)?l().label(code):code):l().all);}
    function fill(){                  /* (the best 30: a whole list of 9,000 airports is slow to open) */
        var t=input.value.toUpperCase(),codes=twComboCodes(kind),first=[],rest=[],i,n,at;
        for(i=0;i<codes.length && first.length<30;i++){n=codes[i]?l().label(codes[i]):l().all;at=n.toUpperCase().indexOf(t);if(!at)first.push(n);else if(at>0 && rest.length<30)rest.push(n);}
        list.textContent='';first.concat(rest).slice(0,30).forEach(function(n){var o=document.createElement('option');o.value=n;list.appendChild(o);});
    }
    function take(){                  /* what was typed or chosen, if it is one: held, and told */
        var t=input.value,c=t?twComboCode(kind,t):null,was=old;
        if(!t || (c===null && t!=l().all))return false;
        show(c);if(old!==was && (self.change || self.key))(self.change || self.key)(held);
        return true;
    }
    /* open, a field is empty and shows what it held as a hint: the list then has everything, and typing replaces */
    input.addEventListener('focus',function(){if(!open){open=true;input.placeholder=held;input.value='';list.textContent='';}});
    input.addEventListener('mousedown',function(){setTimeout(fill,0);});     /* (not on focus: the widget opens a field at its start) */
    input.addEventListener('input',function(e){if(e.inputType!='insertReplacementText' && e.inputType)fill();else if(take())input.blur();});
    input.addEventListener('blur',function(){if(open){take();open=false;input.value=held;}});
    input.addEventListener('keydown',function(e){if(e.keyCode==13)setTimeout(function(){      /* (after a choice in the list is put in) */
        if(open && input.value && !take() && list.firstChild){input.value=list.firstChild.value;take();}
        input.blur();if(self.action)self.action();
    },0);});
    this.initAsAirlineMenu=function(all){twComboLists.airline.all=all || 'All Airlines';kind='airline';};
    this.initAsAirportMenu=function(){kind='airport';};
    this.value=function(){return held;};
    this.setValue=function(v){v=v===null || v===undefined?'':String(v);var c=twComboCode(kind,v);if(c)show(c);else put(v);};
    this.selectedCode=function(){return twComboCode(kind,held);};
    this.setSelectedCode=function(c){show(c);};
    this.selectedIndex=function(){var c=self.selectedCode();return c===null?-1:twComboCodes(kind).indexOf(c);};
    this.setSelectedIndex=function(i){var c=twComboCodes(kind)[i];if(c!==undefined)show(c);};
    this.dataForAirlineCode=function(c){return twAirlines[c]?[c,twAirlines[c]]:null;};
    this.codeForAirlineName=function(n){return twComboCode('airline',n);};
    this.dataForAirportCode=function(c){var a=twAirports[c];return a?[c,a.name,a.name.replace(/ (International |Regional |Municipal |County )*(Airport|Airfield)$/,''),'','']:null;};
    this.setOnchange=function(f){self.change=f;};
    this.setOnkeypress=function(f){self.key=f;};
    this.setOnTargetActionTriggered=function(f){self.action=f;};
    this.setEnabled=function(on){input.disabled=!on;};
    this.selectText=function(){input.focus();};
    this.dismissPopup=function(){};
    this.setNextKeyView=function(){};
}
(function(){
    var made={},st=document.createElement('style');st.textContent='.input::placeholder{color:#FFBA00;opacity:.6}';document.head.appendChild(st);
    Object.defineProperty(document,'embeds',{configurable:true,get:function(){
        ['airlines-input','departCity-input','arriveCity-input'].forEach(function(id){var e=document.getElementById(id);if(e && !made[id])made[id]=new TwCombo(e);});
        return made;
    }});
})();
