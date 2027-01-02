#!/usr/bin/env node
// Zarc Language Server (minimal, no deps). Speaks LSP over stdio.
// Features: diagnostics (zc check), completion, hover, document symbols, go-to-definition (best-effort), formatting none.
const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');

const ZC = process.env.ZARC_ZC || 'zc';
const KEYWORDS = ['if','else','while','loop','for','in','return','break','continue','match','fail','next','reach','grab','with','from','class','alt','trait','impl','distinct','unit','test','bench','as','ship','pub','seed','later','defer','and','or','not','is','true','false','nil','self','extern'];
const TYPES = ['int','float','bool','str','void','i8','i16','i32','i64','u8','u16','u32','u64','f32','f64','c_int','c_char','c_void','c_long','usize','isize','String'];
const BUILTINS = ['print','taut'];

const docs = new Map(); // uri -> {text, version}

function log(msg){ process.stderr.write(`[zarc-lsp] ${msg}\n`); }

let buf = Buffer.alloc(0);
process.stdin.on('data', chunk => {
  buf = Buffer.concat([buf, chunk]);
  while (true) {
    const headerEnd = buf.indexOf('\r\n\r\n');
    if (headerEnd === -1) return;
    const header = buf.slice(0, headerEnd).toString('utf8');
    const m = header.match(/Content-Length:\s*(\d+)/i);
    if (!m) { buf = buf.slice(headerEnd+4); continue; }
    const len = parseInt(m[1], 10);
    const total = headerEnd + 4 + len;
    if (buf.length < total) return;
    const body = buf.slice(headerEnd+4, total).toString('utf8');
    buf = buf.slice(total);
    try { handle(JSON.parse(body)); } catch (e) { log('bad msg: '+e.message); }
  }
});

function send(msg){ const json = JSON.stringify(msg); process.stdout.write(`Content-Length: ${Buffer.byteLength(json,'utf8')}\r\n\r\n${json}`); }
function reply(id, result){ send({jsonrpc:'2.0', id, result}); }
function notify(method, params){ send({jsonrpc:'2.0', method, params}); }

function uriToPath(uri){
  if (uri.startsWith('file://')) return decodeURIComponent(uri.slice(7));
  return uri;
}
function pathToUri(p){ return 'file://' + path.resolve(p); }

function posToOffset(text, line, ch){
  let i=0, l=0, c=0;
  while(i < text.length){
    if (l===line && c===ch) return i;
    if (text[i]==='\n'){ l++; c=0; i++; continue; }
    i++; c++;
  }
  return text.length;
}

function wordAt(text, line, ch){
  const lines = text.split(/\r?\n/);
  const ln = lines[line] || '';
  let s=ch, e=ch;
  while(s>0 && /[A-Za-z0-9_.]/.test(ln[s-1])) s--;
  while(e<ln.length && /[A-Za-z0-9_.]/.test(ln[e])) e++;
  return ln.slice(s,e);
}

function diagnose(uri){
  const p = uriToPath(uri);
  const dir = path.dirname(p);
  const base = path.basename(p);
  // run zc check in file dir so relative grabs resolve
  const r = spawnSync(ZC, ['check', base], { cwd: dir, encoding: 'utf8', timeout: 10000 });
  const out = (r.stdout||'') + '\n' + (r.stderr||'');
  const diags = [];
  const seen = new Set();
  const re = /^(.+?):(\d+):(\d+):\s+(error|warning):\s+(.*)$/gm;
  let m;
  while((m = re.exec(out))){
    const file = path.resolve(dir, m[1]);
    if (file !== path.resolve(p)) continue; // only report for this file
    const line = Math.max(0, parseInt(m[2],10)-1);
    const col = Math.max(0, parseInt(m[3],10)-1);
    const sev = m[4] === 'warning' ? 2 : 1;
    const msg = m[5].trim();
    const key = `${line}:${col}:${msg}`;
    if (seen.has(key)) continue; seen.add(key);
    diags.push({ range:{ start:{line,character:col}, end:{line,character:col+1} }, severity:sev, source:'zc', message:msg });
  }
  notify('textDocument/publishDiagnostics', { uri, diagnostics: diags });
}

function collectSymbols(text){
  const syms = [];
  const lines = text.split(/\r?\n/);
  for(let i=0;i<lines.length;i++){
    const line = lines[i];
    let m;
    if ((m = line.match(/^([A-Za-z_][A-Za-z0-9_]*)\s*::\s*class\b/))) {
      syms.push({name:m[1], kind:5, line:i});
    } else if ((m = line.match(/^([A-Za-z_][A-Za-z0-9_]*)\s*::\s*\(/))) {
      syms.push({name:m[1], kind:12, line:i});
    } else if ((m = line.match(/^\s*([A-Za-z_][A-Za-z0-9_]*)\s*::\s*\(/))) {
      syms.push({name:m[1], kind:6, line:i});
    } else if ((m = line.match(/^([A-Za-z_][A-Za-z0-9_]*)\s*::\s*/))) {
      syms.push({name:m[1], kind:13, line:i});
    }
  }
  return syms;
}

function completionItems(text){
  const items = [];
  for(const k of KEYWORDS) items.push({label:k, kind:14, detail:'keyword'});
  for(const t of TYPES) items.push({label:t, kind:7, detail:'type'});
  for(const b of BUILTINS) items.push({label:b, kind:3, detail:'builtin'});
  // symbols from current doc
  const seen = new Set(items.map(i=>i.label));
  for(const s of collectSymbols(text)){
    if (seen.has(s.name)) continue; seen.add(s.name);
    items.push({label:s.name, kind:s.kind, detail:'symbol'});
  }
  // words
  for(const m of text.matchAll(/\b([A-Za-z_][A-Za-z0-9_]*)\b/g)){
    const w=m[1]; if(seen.has(w)||w.length<2) continue; seen.add(w);
    items.push({label:w, kind:6, detail:'identifier'});
  }
  return items;
}

function hoverInfo(word){
  const k = {
    grab:'Import a module or foreign library. `grab name with "c" from "header.h" as ns`',
    ship:'Export a function with C ABI.',
    seed:'Compile-time evaluation (planned).',
    taut:'Assert/check. Traps on failure, returns its value on success.',
    later:'Marks an async function returning a Bud (planned/built-in).',
    reach:'Await a Bud value (planned/built-in).',
    next:'Yield/return a value from a later function (planned).',
    fail:'Return an error from the current function (error types WIP).',
    defer:'Run expression at scope exit (via ~> / defer).',
    nil:'No value / null for optional/pointer types.',
    print:'Print values to stdout.',
    class:'Define a struct-like type with fields and methods.',
    match:'Pattern match (planned).',
    alt:'Tagged union (planned).',
  };
  if (k[word]) return {contents:{kind:'markdown', value:`**${word}**\n\n${k[word]}`}};
  if (TYPES.includes(word)) return {contents:{kind:'markdown', value:`**${word}** (type)`}};
  return null;
}

function findDefinition(text, word){
  const lines = text.split(/\r?\n/);
  for(let i=0;i<lines.length;i++){
    const line = lines[i];
    const re = new RegExp(`^\\s*(${word})\\s*::`);
    const m = line.match(re);
    if (m){
      const ch = line.indexOf(word);
      return { range:{ start:{line:i, character:ch}, end:{line:i, character:ch+word.length} } };
    }
    // field/param loose match
    const re2 = new RegExp(`\\b${word}\\s*:`);
    const m2 = line.match(re2);
    if (m2 && /^\s*[A-Za-z_]/.test(line)){
      const ch = line.indexOf(word);
      return { range:{ start:{line:i, character:ch}, end:{line:i, character:ch+word.length} } };
    }
  }
  return null;
}

function handle(msg){
  const {id, method, params} = msg;
  if (method === 'initialize'){
    reply(id, {
      capabilities: {
        textDocumentSync: { openClose:true, change:1, save:true },
        completionProvider: { triggerCharacters: ['.', ':', '"'] },
        hoverProvider: true,
        definitionProvider: true,
        documentSymbolProvider: true,
        signatureHelpProvider: { triggerCharacters: ['(', ','] },
      },
      serverInfo: { name: 'zarc-lsp', version: '0.1.0' }
    });
    return;
  }
  if (method === 'initialized') { log('initialized'); return; }
  if (method === 'shutdown') { reply(id, null); return; }
  if (method === 'exit') { process.exit(0); }
  if (method === 'textDocument/didOpen'){
    const {uri, text, version} = params.textDocument; docs.set(uri,{text,version}); diagnose(uri); return;
  }
  if (method === 'textDocument/didChange'){
    const {uri, version} = params.textDocument; const text = params.contentChanges[0].text; docs.set(uri,{text,version}); diagnose(uri); return;
  }
  if (method === 'textDocument/didSave'){
    const {uri} = params.textDocument; diagnose(uri); return;
  }
  if (method === 'textDocument/didClose'){
    const {uri} = params.textDocument; docs.delete(uri); notify('textDocument/publishDiagnostics',{uri, diagnostics:[]}); return;
  }
  if (method === 'textDocument/completion'){
    const doc = docs.get(params.textDocument.uri); reply(id, completionItems(doc?doc.text:'')); return;
  }
  if (method === 'textDocument/hover'){
    const doc = docs.get(params.textDocument.uri); if(!doc){ reply(id,null); return; }
    const w = wordAt(doc.text, params.position.line, params.position.character);
    reply(id, hoverInfo(w)); return;
  }
  if (method === 'textDocument/definition'){
    const doc = docs.get(params.textDocument.uri); if(!doc){ reply(id,null); return; }
    const w = wordAt(doc.text, params.position.line, params.position.character);
    const def = findDefinition(doc.text, w);
    reply(id, def ? { uri: params.textDocument.uri, range: def.range } : null); return;
  }
  if (method === 'textDocument/documentSymbol'){
    const doc = docs.get(params.textDocument.uri); if(!doc){ reply(id,[]); return; }
    const lines = doc.text.split(/\r?\n/);
    reply(id, collectSymbols(doc.text).map(s=>({
      name:s.name, kind:s.kind,
      range:{start:{line:s.line,character:0}, end:{line:s.line, character:(lines[s.line]||'').length}},
      selectionRange:{start:{line:s.line,character:0}, end:{line:s.line, character:(lines[s.line]||'').length}}
    }))); return;
  }
  if (method === 'textDocument/signatureHelp'){
    const doc = docs.get(params.textDocument.uri); if(!doc){ reply(id,null); return; }
    reply(id, signatureHelp(doc.text, params.position.line, params.position.character)); return;
  }
  if (id !== undefined) reply(id, null);
}

function signatureHelp(text, line, ch){
  const lines = text.split(/\r?\n/);
  const ln = (lines[line]||'').slice(0,ch);
  // find function name before '('
  const m = ln.match(/([A-Za-z_][A-Za-z0-9_.]*)\s*\([^()]*$/);
  if(!m) return null;
  const name = m[1].split('.').pop();
  // find definition
  for(let i=0;i<lines.length;i++){
    const dm = lines[i].match(new RegExp('^\\s*'+name+'\\s*::\\s*\\(([^)]*)\\)\\s*(?:->\\s*([^\\{]+))?'));
    if(dm){
      const params = dm[1].trim();
      const ret = (dm[2]||'void').trim();
      return { signatures:[{ label: `${name}(${params}) -> ${ret}`, parameters: params? params.split(',').map(s=>({label:s.trim()})) : [] }] };
    }
  }
  return null;
}
