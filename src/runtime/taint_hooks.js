// ruyijs taint lineage hooks (v1).
// Inject into the page realm after the trace bridge (__traceCtl) exists.
// Public API:
//   window.__taintCtl.root(value, {rootId,url,kind}) -> boolean
//   window.__taintCtl.install() -> boolean
//   window.__taintCtl.state() -> object
// The script never starts trace itself. Start/stop/flush use __traceCtl.trace.
(function(global){
  'use strict';
  if (global.__taintCtl && global.__taintCtl.__installed) return;
  var TAG = '__ruyijsTaintLineage__';
  var seq = 0;
  var installed = false;
  var armed = false;
  var roots = Object.create(null);
  var seenCandidates = Object.create(null);
  var chainLimit = 4000;

  function bridge(){
    return global.__traceCtl || (global.ruyijs && global.ruyijs.trace ? global.ruyijs : null);
  }
  function now(){ return Date.now(); }
  // Sink each record into the C++ taint channel via the bridge. Records are
  // never allowed to block or throw into page code.
  var records = [];
  function sink(ev){
    ev.seq = seq++;
    ev.channel = 'taint';
    ev.ts = now();
    var line;
    try { line = JSON.stringify(ev); } catch(e){ return false; }
    if (records.length < 50000) records.push(line);
    var b = bridge();
    if (b && b.traceRecord) { try { b.traceRecord('taint', line); } catch(e){} }
    return true;
  }
  function esc(s){
    return String(s).replace(/\\/g,'\\\\').replace(/"/g,'\\"').replace(/\n/g,'\\n').replace(/\r/g,'\\r');
  }
  function hashString(s){
    var h = 2166136261 >>> 0;
    for (var i=0;i<s.length;i++){ h ^= s.charCodeAt(i); h = Math.imul(h, 16777619) >>> 0; }
    return ('00000000'+h.toString(16)).slice(-8);
  }
  // Save raw slice before wrapping: brief() must not re-enter hooked methods.
  var RAW_SLICE = String.prototype.slice;
  function brief(v){
    if (typeof v === 'string') return {t:'s', len:v.length, h:hashString(v), head:RAW_SLICE.call(v,0,60)};
    if (v && typeof v.length === 'number') return {t:'a', len:v.length};
    if (v && typeof v === 'object') return {t:'o', keys:Object.keys(v).slice(0,10)};
    return {t:typeof v};
  }
  // Primitive strings cannot carry hidden properties. Use a content-keyed
  // side table for tainted strings. Only values produced from a tainted root
  // are inserted, so the table stays bounded by the monitored lineage.
  var stringTags = new Map();
  function getTag(v){
    try {
      if (typeof v === 'string') return stringTags.get(v) || null;
      if (v && typeof v === 'object') return v[TAG] || null;
    } catch(e){}
    return null;
  }
  function setTag(v, tag){
    try {
      if (typeof v === 'string') {
        if (stringTags.size < 2000) stringTags.set(v, tag);
        return v;
      }
      if (v && typeof v === 'object') { Object.defineProperty(v, TAG, {value:tag, configurable:true, writable:true, enumerable:false}); }
    } catch(e){}
    return v;
  }
  function mergeTags(values){
    var out = null;
    for (var i=0;i<values.length;i++){
      var t = getTag(values[i]);
      if (!t) continue;
      if (!out) out = {rootId:t.rootId, rootUrl:t.rootUrl, path:[]};
      if (t.path && out.path.length < chainLimit) out.path = out.path.concat(t.path);
    }
    return out;
  }
  function record(op, inputs, output, extra){
    var tag = mergeTags(inputs);
    if (!tag) return output;
    var rec = {event:'propagate', op:op, rootId:tag.rootId, rootUrl:tag.rootUrl,
               input:inputs.map(brief), output:brief(output), path:tag.path.slice(-20)};
    if (extra) rec.meta = extra;
    sink(rec);
    checkCandidate(output, tag);
    return setTag(output, {rootId:tag.rootId, rootUrl:tag.rootUrl, path:tag.path.concat([op]).slice(-chainLimit)});
  }
  function wrapMethod(proto, name, transform){
    if (!proto) return;
    var orig = proto[name];
    if (typeof orig !== 'function' || orig.__ruyijsTaintWrapped) return;
    function wrapped(){
      var args = Array.prototype.slice.call(arguments);
      var out = orig.apply(this, args);
      try {
        var tag = mergeTags([this].concat(args));
        if (tag) {
          sink({event:'propagate', op:name, rootId:tag.rootId, rootUrl:tag.rootUrl,
                input:[brief(this)].concat(args.map(brief)), output:brief(out),
                path:tag.path.slice(-20)});
          checkCandidate(out, tag);
          out = setTag(out, {rootId:tag.rootId, rootUrl:tag.rootUrl,
                             path:tag.path.concat([name]).slice(-chainLimit)});
        }
      } catch(e){}
      return out;
    }
    wrapped.__ruyijsTaintWrapped = true;
    try { Object.defineProperty(wrapped, 'name', {value:name, configurable:true}); } catch(e){}
    try { proto[name] = wrapped; } catch(e){}
  }

  // --- tokenFromPair check (inlined from release/lib/token-generator.cjs) ---
  var LT=[3,6,4,11];
  function f5(chunk,Fprev){
    var v=LT.slice(), n=Fprev%LT.length;
    for(var k=0;k<chunk.length;k++){
      var c=chunk.charCodeAt(k);
      v[n]=(((v[n]<<5)^Math.pow(c-LT[n],3))+(v[n]>>3))/LT[n]|0;
      n=(n+1)%LT.length;
    }
    return Math.abs(v[0]^v[1]^v[2]^v[3]);
  }
  function lcgRng(seedF){var L=seedF;return function(){L=(11*L+17)%25;return L/25}}
  function shuffleBytes(arr,seedF){
    var n=arr.length,rng=lcgRng(seedF),out=arr.slice();
    for(var L=0;L<n;L++){var j=L+Math.floor(rng()*(n-L));var x=out[L];out[L]=out[j];out[j]=x}
    return out;
  }
  function deriveKey(seed){
    var F=0,words=[];
    for(var D=0;D<=Math.floor(seed.length/12);D++){F=f5(RAW_SLICE.call(seed,D*12,(D+1)*12),F);words.push(F)}
    var pre=[];
    for(var i=0;i<words.length;i++){var w=words[i];pre.push((w>>>24)&255,(w>>>16)&255,(w>>>8)&255,w&255)}
    pre=pre.slice(0,12);
    return shuffleBytes(pre,words[words.length-1]);
  }
  function b64uBytes(s){
    s=s.replace(/-/g,'+').replace(/_/g,'/');while(s.length%4)s+='=';
    var bin=atob(s),out=new Uint8Array(bin.length);
    for(var i=0;i<bin.length;i++)out[i]=bin.charCodeAt(i);
    return out;
  }
  function decodeUtf8(bytes){
    try{return new TextDecoder('utf-8').decode(bytes)}catch(e){return ''}
  }
  function tokenFromPair(S,F){
    try{
      if(typeof S!=='string'||typeof F!=='string'||S[0]!=='B')return null;
      var ct=b64uBytes(RAW_SLICE.call(S,1));
      var key=deriveKey(F+' parent component');
      var plain=new Uint8Array(ct.length);
      for(var i=0;i<ct.length;i++)plain[i]=ct[i]^key[i%12];
      var json=decodeUtf8(plain);
      var m=json.match(/"response":"(0cAF[^"]+)"/);
      return m?m[1]:null;
    }catch(e){return null}
  }
  function checkCandidate(v, tag){
    if (stopped) return;
    if (typeof v !== 'string') return;
    var kind = null;
    if (/^B[A-Za-z0-9_-]{1000,}$/.test(v)) kind='S';
    else if (/^x[a-z0-9]{12}$/.test(v)) kind='F';
    if (!kind) return;
    var key = kind + ':' + hashString(v);
    if (seenCandidates[key]) return;
    seenCandidates[key]=true;
    sink({event:'candidate', kind:kind, rootId:tag.rootId, valueLen:v.length, valueHash:hashString(v)});
    if (kind==='S') roots[tag.rootId] = roots[tag.rootId] || {S:null,F:[]};
    var root = roots[tag.rootId];
    if (kind==='S') root.S = v;
    else root.F.push(v);
    if (!root.S) return;
    for (var i=0;i<root.F.length;i++){
      var tok=tokenFromPair(root.S, root.F[i]);
      if (tok && tok.indexOf('0cAF')===0){
        stopped=true;
        sink({event:'sf_hit', rootId:tag.rootId, Slen:root.S.length, F:root.F[i], token:tok, path:tag.path.slice(-30)});
        try {
          var b=bridge();
          if(b&&b.trace){b.trace('stop','{"channel":"taint"}');b.trace('flush','{"channel":"taint"}')}
        } catch(e){}
        return;
      }
    }
  }

  var stopped=false;
  function install(){
    if (installed) return true;
    installed=true;
    // String methods.
    wrapMethod(String.prototype,'slice');
    wrapMethod(String.prototype,'substr');
    wrapMethod(String.prototype,'substring');
    wrapMethod(String.prototype,'split');
    wrapMethod(String.prototype,'concat');
    wrapMethod(String.prototype,'charAt');
    wrapMethod(String.prototype,'toUpperCase');
    wrapMethod(String.prototype,'toLowerCase');
    wrapMethod(Array.prototype,'join');
    wrapMethod(Array.prototype,'at');
    wrapMethod(String.prototype,'replace');
    wrapMethod(String.prototype,'replaceAll');
    wrapMethod(String.prototype,'trim');
    wrapMethod(Uint8Array.prototype,'slice');
    wrapMethod(Uint8Array.prototype,'subarray');
    wrapMethod(ArrayBuffer.prototype,'slice');
    if (global.atob) {
      var atobOrig=global.atob;
      global.atob=function(s){var out=atobOrig.call(this,s);var t=getTag(s);if(t){sink({event:'propagate',op:'atob',rootId:t.rootId,rootUrl:t.rootUrl,input:[brief(s)],output:brief(out)});checkCandidate(out,t);out=setTag(out,{rootId:t.rootId,rootUrl:t.rootUrl,path:t.path.concat(['atob']).slice(-chainLimit)})}return out};
    }
    if (String.fromCharCode) {
      var fcc=String.fromCharCode;
      String.fromCharCode=function(){var out=fcc.apply(this,arguments);var tag=mergeTags(Array.prototype.slice.call(arguments));if(tag){sink({event:'propagate',op:'String.fromCharCode',rootId:tag.rootId,rootUrl:tag.rootUrl,input:Array.prototype.slice.call(arguments).map(brief),output:brief(out),path:tag.path.slice(-20)});checkCandidate(out,tag);out=setTag(out,{rootId:tag.rootId,rootUrl:tag.rootUrl,path:tag.path.concat(['String.fromCharCode']).slice(-chainLimit)})}return out};
    }
    if (global.JSON && JSON.parse) {
      var jp=JSON.parse;
      JSON.parse=function(s,r){var out=jp.call(this,s,r);var t=getTag(s);if(t){sink({event:'propagate',op:'JSON.parse',rootId:t.rootId,rootUrl:t.rootUrl,input:[brief(s)],output:brief(out)});return setTag(out,{rootId:t.rootId,rootUrl:t.rootUrl,path:['JSON.parse']})}return out};
    }
    return true;
  }
  function root(value, meta){
    meta=meta||{};
    if (!installed) install();
    stopped=false;
    var rootId=meta.rootId||('root:'+Date.now());
    var rootUrl=meta.url||'';
    roots[rootId]={S:null,F:[]};
    sink({event:'root', rootId:rootId, url:rootUrl, kind:meta.kind||'', value:brief(value)});
    // Tagging primitive roots is not reliable. The caller should pass the
    // response through a wrapped operation; this records the root itself and
    // enables candidate pairing even when lineage propagation is partial.
    var tag={rootId:rootId,rootUrl:rootUrl,path:['root']};
    if (typeof value==='string') checkCandidate(value,tag);
    return setTag(value,tag);
  }
  global.__taintCtl={
    __installed:true,
    install:install,
    root:root,
    state:function(){return {installed:installed, stopped:stopped, roots:Object.keys(roots), candidates:Object.keys(seenCandidates).length, seq:seq, records:records.length}},
    drain:function(){var out=records;records=[];return out},
    tokenFromPair:tokenFromPair,
    check:function(S,F,tag){
      var t={rootId:(tag&&tag.rootId)||'manual',rootUrl:'',path:[]};
      var rootId=t.rootId;
      roots[rootId]=roots[rootId]||{S:null,F:[]};
      roots[rootId].S=S;
      roots[rootId].F.push(F);
      checkCandidate(S,t);
      checkCandidate(F,t);
      return tokenFromPair(S,F);
    }
  };
})(window);
