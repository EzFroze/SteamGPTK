// SteamGPTK fork modifications, 2026-10-15. Existing component licenses apply.
// Enables Steam Play in the UI/enables the Compatibility tab in game properties
#include "webpatch.h"
#include "../util/log.h"

#include <stdlib.h>
#include <string.h>

#define NP_C1 "\001"
#define NP_C2 "\002"
#define NP_C3 "\003"
#define NP_C4 "\004"
#define NP_C5 "\005"
#define NP_C6 "\006"
#define NP_C7 "\007"
#define NP_C8 "\010"
#define NP_CAP_MAX 8

typedef struct {
    const char *find;
    const char *replace;
    int         expect;   // exact occurrence count, else abort
} np_gate_t;

typedef struct { const char *at; size_t len; } np_cap_t;

static int is_ident_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '$';
}

static int cap_index(unsigned char c) {
    return (c >= 1 && c <= NP_CAP_MAX) ? c - 1 : -1;
}

static size_t match_at(const char *src, size_t len, size_t pos,
                       const char *find, np_cap_t *caps) {
    for (int i = 0; i < NP_CAP_MAX; i++) { caps[i].at = NULL; caps[i].len = 0; }

    size_t s = pos;
    for (const char *f = find; *f; f++) {
        int ci = cap_index((unsigned char)*f);
        if (ci < 0) {
            if (s >= len || src[s] != *f) return 0;
            s++;
            continue;
        }

        size_t run = 0;
        while (s + run < len && is_ident_char((unsigned char)src[s + run])) run++;
        if (run == 0) return 0;

        if (caps[ci].at) {
            if (run != caps[ci].len || memcmp(src + s, caps[ci].at, run) != 0)
                return 0;
        } else {
            caps[ci].at = src + s;
            caps[ci].len = run;
        }
        s += run;
    }
    return s - pos;
}

static size_t count_matches(const char *src, size_t len, const char *find) {
    np_cap_t caps[NP_CAP_MAX];
    size_t n = 0;
    for (size_t i = 0; i < len; ) {
        size_t used = match_at(src, len, i, find, caps);
        if (used) { n++; i += used; } else i++;
    }
    return n;
}

typedef struct { char *buf; size_t len, cap; } np_out_t;

static int out_reserve(np_out_t *o, size_t extra) {
    if (o->len + extra + 1 <= o->cap) return 1;
    size_t want = o->cap ? o->cap : 1024;
    while (want < o->len + extra + 1) want *= 2;
    char *grown = realloc(o->buf, want);
    if (!grown) return 0;
    o->buf = grown;
    o->cap = want;
    return 1;
}

static int out_put(np_out_t *o, const char *p, size_t n) {
    if (!out_reserve(o, n)) return 0;
    memcpy(o->buf + o->len, p, n);
    o->len += n;
    return 1;
}

static int out_expand(np_out_t *o, const char *replace, const np_cap_t *caps) {
    for (const char *r = replace; *r; r++) {
        int ci = cap_index((unsigned char)*r);
        if (ci < 0) {
            if (!out_put(o, r, 1)) return 0;
        } else {
            if (!caps[ci].at) return 0;
            if (!out_put(o, caps[ci].at, caps[ci].len)) return 0;
        }
    }
    return 1;
}

// SteamGPTK compatibility options. Executable picker adapted from upstream 0d6f6e0.
#define NP_CX_LAUNCH_PARSE \
    "E=(()=>{let i=0,c=[];const cs=[c]," \
    "qs=x=>{while(i<o.length&&o[i]!==x)i+=x!==\"'\"&&o[i]==='\\\\'?2:1;i++}," \
    "nest=(a,b)=>{for(let d=1;i<o.length&&d;){const x=o[i++];" \
    "if(x==='\\\\')i++;else if(\"'\\\"`\".includes(x))qs(x);else if(x===a)d++;else if(x===b)d--}}," \
    "wd=()=>{const s=i;let v=\"\",q=0,l=1;while(i<o.length){const x=o[i];" \
    "if(q===39){if(x===\"'\")q=0;else v+=x;i++;continue}" \
    "if(x==='\\\\'){const n=o[i+1]||\"\";if(q&&!'\"\\\\$`\\n'.includes(n)){v+=x;i++;continue}" \
    "if(n!=='\\n')v+=n;i+=2;continue}" \
    "if(x==='\"'){q=q?0:34;i++;continue}" \
    "if(!q&&' \\t\\n;&|<>()'.includes(x))break;" \
    "if(!q&&x===\"'\"){q=39;i++;continue}" \
    "if(x==='`'){l=0;i++;qs(x);continue}" \
    "if(x==='$'){l=0;const n=o[i+1];if(n==='('||n==='{'){i+=2;nest(n,n==='('?')':'}');continue}}" \
    "v+=x;i++}return{start:s,end:i,value:l?v:null}};" \
    "while(i<o.length){const x=o[i],r=/^(<<-|<<|>>|<&|>&|<>|>\\||&>>|&>|<|>)/.exec(o.slice(i));" \
    "if(x===' '||x==='\\t')i++;" \
    "else if(x==='\\\\'&&o[i+1]==='\\n')i+=2;" \
    "else if(x==='#')while(i<o.length&&o[i]!=='\\n')i++;" \
    "else if(r)i+=r[0].length;" \
    "else if(';&|\\n()'.includes(x)){i++;cs.push(c=[])}" \
    "else{const w=wd();if(!c.length&&/^(if|then|else|elif|do|while|until|!|\\{)$/" \
    ".test(o.slice(w.start,w.end)))cs.push(c=[]);else c.push(w)}}" \
    "const m=w=>/%command%/i.test(o.slice(w.start,w.end)),G=cs.find(c=>c.some(m));" \
    "if(!G)return{p:0,e:(cs[0]||[]).filter(w=>/^[A-Za-z_]\\w*=/.test(o.slice(w.start,w.end))),ev:0};" \
    /* "env FOO=bar %command%" is how a launch option carries a variable here, since Steam
       runs /usr/bin/env, which assigns and then execs. Reading from after that word is
       what lets the panel see those values, and write a new one inside the env call
       rather than in front of it, where it would travel as an argument. */ \
    "const ev=w=>/^(\\/usr\\/bin\\/)?env$/.test(o.slice(w.start,w.end))," \
    "as=w=>/^[A-Za-z_]\\w*=/.test(o.slice(w.start,w.end))," \
    "a=G.length>1&&/^(exec|command)$/.test(o.slice(G[0].start,G[0].end))?1:0," \
    "b=a+(G.length>a+1&&ev(G[a])&&(as(G[a+1])||m(G[a+1]))?1:0);" \
    "return{p:G[b].start,e:G.slice(b).filter(as),ev:b>a,c:G.find(m)}})(),"

#define NP_CX_LAUNCH \
    "(o,id)=>{const " NP_CX_LAUNCH_PARSE \
    "alias=k=>k.startsWith(\"STEAMGPTK_\")?\"NOTPROTON_\"+k.slice(10):k," \
    "g=k=>{for(const n of [k,alias(k)]){const p=E.e.filter(w=>o.startsWith(n+\"=\",w.start)).pop();if(p)return p.value===null?o.slice(p.start+n.length+1,p.end):p.value.slice(n.length+1)}return\"\"}," \
    "qv=v=>/^[\\w.,:=\\/+@%-]*$/.test(v)?v:\"'\"+v.replace(/'/g,\"'\\\\''\")+\"'\"," \
    "s=ps=>{const add=ps.filter(p=>p[1]).map(p=>p[0]+\"=\"+qv(p[1])).join(\" \");let r=\"\",at=0;" \
    "E.e.forEach(w=>{if(ps.some(p=>[p[0],alias(p[0])].some(k=>o.startsWith(k+\"=\",w.start)))){r+=o.slice(at,w.start);at=w.end;while(o[at]===\" \"||o[at]===\"\\t\")at++}});r+=o.slice(at);" \
    "if(add){if(!/%command%/i.test(r))r=\"env \"+add+\" %command%\"+(r.trim()?\" \"+r:\"\");else r=r.slice(0,E.p)+(E.ev?\"\":\"env \")+add+\" \"+r.slice(E.p)}" \
    "SteamClient.Apps.SetAppLaunchOptions(id,r.trim()===\"%command%\"?\"\":r)};return{g,s,c:E.c}}"

#define NP_CX_TARGET \
    "(o,id,home)=>{" \
    "const q=v=>\"'\"+v.replace(/'/g,\"'\\\\''\").replace(/%(?=command%)/gi,\"%'\\\"\\\"'\")+\"'\"," \
    "h=\"sh -c \"+q('exe=$1 dir=$2 found= prev=; shift 2; for arg in \"$@\"; do shift; '+" \
    "'if [ -z \"$found\" ] && [ \"$prev\" = waitforexitandrun ]; then arg=$exe found=1; fi; prev=$arg; set -- \"$@\" \"$arg\"; done; '+" \
    "'if [ \"$found\" ]; then export STEAMGPTK_CUSTOM_EXECUTABLE=$exe; cd \"${dir:-${exe%/*}/}\" || exit; fi; exec \"$@\"')+\" sh \"," \
    "at=o.indexOf(h)," \
    "m=at<0?null:/^('(?:[^']|'\\\\''|'\"\"')*') ('(?:[^']|'\\\\''|'\"\"')*') %command%/.exec(o.slice(at+h.length))," \
    "rd=v=>v.slice(1,-1).replace(/'\\\\''|'\"\"'/g,x=>x[1]===\"\\\\\"?\"'\":\"\")," \
    "b=m?o.slice(0,at)+\"%command%\"+o.slice(at+h.length+m[0].length):o;" \
    "return{home,ex:m?rd(m[1]):\"\",sd:m?rd(m[2]):\"\",write:(e,d)=>{" \
    "const B=/%command%/i.test(b)?b:\"%command%\"+(b.trim()?\" \"+b:\"\"),c=MSCXLaunch(B,id).c;" \
    "if(!c||!/^%command%$/i.test(B.slice(c.start,c.end)))return;" \
    "const r=B.slice(0,c.start)+(e?h+q(e)+\" \"+q(d)+\" %command%\":\"%command%\")+B.slice(c.end);" \
    "SteamClient.Apps.SetAppLaunchOptions(id,r.trim()===\"%command%\"?\"\":r)}}}"

#define NP_CX_EXECUTABLE(RT, BARREL) \
    "pk=(q,f)=>SteamClient.System.OpenFileDialog(q).then(p=>p&&f(p),()=>{})," \
    "bt=(l,f,k)=>(0," RT ".jsx)(" BARREL ".$n,{className:\"MSCXSetBtn\",onClick:f,children:l},k)," \
    "xf=(k,l,d,children)=>(0," RT ".jsx)(" BARREL ".D0,{label:l,description:d,childrenContainerWidth:\"min\",children:(0," RT ".jsx)(\"div\",{className:\"MSCXBtns\",children})},k)," \
    "ex=X.ex,exd=ex.replace(/\\/[^\\/]*$/,\"\")||\"/\",sd=X.sd||exd," \
    "exe=(ours||ex)&&(0," RT ".jsxs)(" BARREL ".XY,{label:\"Launch Executable\",children:[" \
    "xf(\"target\",\"Executable\",ex||undefined,[ex&&bt(\"Remove\",()=>X.write(\"\",\"\"),\"remove\")," \
    "ours&&bt(\"Browse...\",()=>pk({strTitle:\"Choose a Program to Launch\",rgFilters:[{strFileTypeName:\"Windows Programs (*.exe, *.bat)\",rFilePatterns:[\"*.exe\",\"*.bat\"],bUseAsDefault:!0}],strInitialFile:ex||t.strInstallFolder||\"\"},p=>X.write(p,\"\")),\"pick\")])," \
    "ours&&ex&&xf(\"dir\",\"Start Executable From\",sd,[sd!==exd&&bt(\"Reset\",()=>X.write(ex,\"\"),\"reset\")," \
    "bt(\"Browse...\",()=>pk({strTitle:\"Choose Start Directory\",strInitialFile:sd,bChooseDirectory:!0},p=>{const n=p.replace(/\\/+$/,\"\")||\"/\";X.write(ex,n===exd?\"\":n)}),\"pick\")])]},\"exe\"),"


#define NP_CX_OPTIONS_CSS \
    "\".MSCXPanel{margin-top:10px}" \
    ".MSCXPanel .MSCXRow{display:flex;flex-direction:row;padding:9px;margin:0;" \
    "color:#dfe3e6;background:rgba(59,63,72,.5);border-radius:3px}" \
    ".MSCXPanel .MSCXRow:hover{box-shadow:0 6px 8px 0 rgba(0,0,0,.16)}" \
    ".MSCXNoBottomGap{margin-bottom:0}\""

#define NP_CX_OPTIONS_BODY(ARG, RT, BARREL) \
    ARG "=>{" \
    "const t=" ARG ".details,o=t.strLaunchOptions||\"\"," \
    "MSCXLaunch=" NP_CX_LAUNCH ",lx=MSCXLaunch(o,t.unAppID),g=lx.g,s=lx.s," \
    "ours=!t.strCompatToolName||[\"steamgptk-proton\",\"notproton-proton\"].includes(t.strCompatToolName)," \
    "X=(" NP_CX_TARGET ")(o,t.unAppID,t.strInstallFolder||\"\")," \
    NP_CX_EXECUTABLE(RT, BARREL) \
    "T=(ks,l,on,off)=>(0," RT ".jsx)(" BARREL ".Yh,{className:\"MSCXRow\",label:l," \
    "checked:g(ks[0])===on," \
    "onChange:v=>s(ks.map(k=>[k,v?on:(off||\"\")]))},ks[0])," \
    "b=g(\"CX_GRAPHICS_BACKEND\")," \
    "dm=\"\"===b||\"d3dmetal\"===b," \
    "dx=\"\"===b||\"dxmt\"===b," \
    "sw=\"1\"===g(\"DXMT_METALFX_SPATIAL_SWAPCHAIN\")," \
    "F=\"d3d11.metalSpatialUpscaleFactor=\"," \
    "fk=e=>/^[ \\t\\r]*d3d11\\.metalSpatialUpscaleFactor[ \\t\\r]*=/.test(e)," \
    "FP=\"d3d11.preferredMaxFrameRate=\"," \
    "fpk=e=>/^[ \\t\\r]*d3d11\\.preferredMaxFrameRate[ \\t\\r]*=/.test(e)," \
    "cf=g(\"DXMT_CONFIG\")," \
    "fe=cf.split(\";\").filter(e=>e.trim())," \
    "fx=v=>fe.filter(e=>!fk(e)).concat(v?[F+v]:[]).join(\";\")," \
    "fxFps=v=>fe.filter(e=>!fpk(e)).concat(v?[FP+v]:[]).join(\";\")," \
    "pf=c=>{const v=(c.split(\";\").filter(fk).pop()||\"=2\").replace(/^[^=]*=/,\"\").replace(/\"/g,\"\").trim().split(/\\s/)[0];" \
    "return Math.max(isNaN(+v)?2:+v,1)}," \
    "pfp=c=>{const v=(c.split(\";\").filter(fpk).pop()||\"\").replace(/^[^=]*=/,\"\").replace(/\"/g,\"\").trim().split(/\\s/)[0];" \
    "return 0===+v?\"\":v}," \
    "fn=pf(cf),fnFps=pfp(cf)," \
    "U=[{data:\"\",label:\"Off\"}," \
    "{data:\"1.5\",label:\"1.5x\"}," \
    "{data:\"1.72\",label:\"1.72x\"}," \
    "{data:\"2.0\",label:\"2x\"}," \
    "{data:\"3.0\",label:\"3x\"}]," \
    "FPS=[{data:\"\",label:\"Off\"}," \
    "{data:\"30\",label:\"30 FPS\"}," \
    "{data:\"40\",label:\"40 FPS\"}," \
    "{data:\"60\",label:\"60 FPS\"}," \
    "{data:\"120\",label:\"120 FPS\"}," \
    "{data:\"144\",label:\"144 FPS\"}]," \
    "B=[{data:\"\",label:\"Automatic\"}," \
    "{data:\"d3dmetal\",label:\"D3DMetal\"}," \
    "{data:\"dxmt\",label:\"DXMT\"}," \
    "{data:\"dxvk\",label:\"DXVK\"}," \
    "{data:\"wined3d\",label:\"WineD3D\"}];" \
    "if(t.unAppID<2147483648&&(t.vecPlatforms||[]).indexOf(\"osx\")>=0" \
    "&&!t.strCompatToolName)return null;" \
    "return(0," RT ".jsx)(\"div\",{className:\"MSCXPanel\",children:(0," RT ".jsxs)(" RT ".Fragment,{children:[" \
    "(0," RT ".jsx)(\"style\",{children:" NP_CX_OPTIONS_CSS "})," \
    "(0," RT ".jsxs)(" BARREL ".XY,{label:\"Graphics\",children:[" \
    "(0," RT ".jsx)(" BARREL ".m,{rgOptions:B,\"aria-label\":\"Graphics backend\",selectedOption:b," \
    "onChange:v=>s([[\"CX_GRAPHICS_BACKEND\",v.data]]" \
    ".concat(\"\"===v.data||\"d3dmetal\"===v.data?[]:[[\"D3DM_ENABLE_METALFX\",\"\"]])" \
    ".concat(\"\"===v.data||\"dxmt\"===v.data?[]:" \
    "[[\"DXMT_METALFX_SPATIAL_SWAPCHAIN\",\"\"],[\"DXMT_CONFIG\",\"\"]])" \
    ".concat(\"dxmt\"===v.data?[]:[[\"DXMT_ENABLE_NVEXT\",\"\"]]))})," \
    "T([\"MTL_HUD_ENABLED\"],\"Metal HUD\",\"1\")," \
    "dm&&T([\"D3DM_ENABLE_METALFX\"],\"DLSS\",\"1\")," \
    "\"dxmt\"===b&&T([\"DXMT_ENABLE_NVEXT\"],\"DLSS\",\"1\")," \
    "T([\"ROSETTA_ADVERTISE_AVX\"],\"Advertise AVX2 to Rosetta\",\"1\",\"0\")," \
    "T([\"WINEMSYNC\"],\"MSync\",\"1\",\"0\")," \
    "T([\"STEAMGPTK_RETINA\"],\"High Resolution\",\"1\",\"0\")," \
    "(0," RT ".jsx)(" BARREL ".Yh,{className:\"MSCXRow\",label:\"Don't Scale Windows DPI (Fixes games that only offer low resolutions when High Resolution is on)\"," \
    "checked:\"0\"===g(\"STEAMGPTK_RETINA_DPI\"),onChange:v=>s([[\"STEAMGPTK_RETINA_DPI\",v?\"0\":\"\"]])},\"STEAMGPTK_RETINA_DPI\")" \
    "]},\"gfx\")," \
    "dx&&(0," RT ".jsx)(" BARREL ".XY," \
    "{label:\"MetalFX Upscaling (Samples from the resolution the game is set to)\"," \
    "children:(0," RT ".jsx)(" BARREL ".m,{rgOptions:U,\"aria-label\":\"MetalFX upscaling factor\"," \
    "selectedOption:sw?(U.find(u=>u.data&&+u.data===fn)||{data:String(fn)}).data:\"\"," \
    "onChange:v=>s(v.data?[[\"DXMT_METALFX_SPATIAL_SWAPCHAIN\",\"1\"],[\"DXMT_CONFIG\",fx(v.data)]]" \
    ":[[\"DXMT_METALFX_SPATIAL_SWAPCHAIN\",\"\"],[\"DXMT_CONFIG\",fx(\"\")]])})},\"usf\")," \
    "dx&&(0," RT ".jsx)(" BARREL ".XY," \
    "{label:\"DXMT Frame Rate Limit\"," \
    "children:(0," RT ".jsx)(" BARREL ".m,{rgOptions:FPS,\"aria-label\":\"DXMT frame rate limit\"," \
    "selectedOption:(FPS.find(u=>u.data===fnFps)||{data:fnFps}).data," \
    "onChange:v=>s([[\"DXMT_CONFIG\",fxFps(v.data)]])})},\"fps\")," \
    "ours&&(0," RT ".jsxs)(" BARREL ".XY,{label:\"Miscellaneous\",children:[" \
    "(0," RT ".jsx)(" BARREL ".Yh,{className:\"MSCXRow\",label:\"Disable macOS Game Mode\"," \
    "checked:\"0\"===g(\"STEAMGPTK_GAME_MODE\"),onChange:v=>s([[\"STEAMGPTK_GAME_MODE\",v?\"0\":\"\"]])},\"STEAMGPTK_GAME_MODE\")" \
    "]},\"misc\")," \
    "exe]})})}"

// The beta imports individual controls instead of a component namespace. Use
// its existing settings section and standard form controls in the same React tree.
#define NP_CX_OPTIONS_STATEMENT_UI \
    "var MSCXControls={get XY(){return " NP_C4 "}," \
    "m:({rgOptions,selectedOption,onChange,...p})=>(0," NP_C3 ".jsx)('select',{...p,value:selectedOption," \
    "onChange:e=>onChange({data:e.target.value}),children:rgOptions.map(o=>(0," NP_C3 \
    ".jsx)('option',{value:o.data,children:o.label},o.data))})," \
    "Yh:({className,label,checked,onChange})=>(0," NP_C3 ".jsxs)('label',{className,children:[" \
    "(0," NP_C3 ".jsx)('input',{type:'checkbox',checked,onChange:e=>onChange(e.target.checked)}),label]})," \
    "D0:({label,description,children})=>(0," NP_C3 ".jsxs)('div',{children:[label," \
    "description&&(0," NP_C3 ".jsx)('div',{children:description}),children]})," \
    "$n:p=>(0," NP_C3 ".jsx)('button',{type:'button',...p})};var MSCXOpts=" NP_CX_OPTIONS_BODY("np", NP_C3, "MSCXControls") ";"

#define NP_STEAMGPTK_HINT \
    "\"Select SteamGPTK (Wine / GPTK) under Properties > Compatibility to install and run the Windows version.\""

#define NP_CX_OPTIONS_COMPONENT \
    "MSCXOpts=" NP_CX_OPTIONS_BODY("e", "i", "c") ","

// Valve is testing a new compatibility page UI, this logic relates to supporting that
#define NP_CX_OPTIONS_STATEMENT \
    "var MSCXOpts=" NP_CX_OPTIONS_BODY("np", NP_C3, NP_C4) ";"

static const np_gate_t g_gates_forcetool[] = {
    // SteamPlay settings section
    { "function ue(e){return(0,T.CI)()?",
      "function ue(e){return true?", 1 },
    // AppProperties Compatibility tab (app and non-Steam-shortcut variants)
    { "(0,f.CI)()&&o.push({title:(0,A.we)(\"#AppProperties_CompatibilityPage\")",
      "true&&o.push({title:(0,A.we)(\"#AppProperties_CompatibilityPage\")", 2 },
    // Settings page Compatibility entry, keeping the SteamOS exclusion (!rf())
    { "Compatibility:{visible:t&&(0,f.CI)()&&!(0,f.rf)()",
      "Compatibility:{visible:t&&true&&!(0,f.rf)()", 1 },
    { "return(0,i.jsxs)(i.Fragment,{children:[0!=a.length&&(0,i.jsx)(_r,{label:(0,A.we)"
      "(\"#AppProperties_CompatilibityForceTool\"),checked:g,onChange:C,disabled:!r||0===a.length}),"
      "g&&a.length>0&&(0,i.jsx)(c.m,{strClassName:K().TopGap,rgOptions:d,"
      "selectedOption:t.strCompatToolName,onChange:e=>SteamClient.Apps.SpecifyCompatTool"
      "(t.unAppID,e.data)})]})",
      "return(0,i.jsxs)(i.Fragment,{children:[0!=a.length&&(0,i.jsx)(_r,{label:(0,A.we)"
      "(\"#AppProperties_CompatilibityForceTool\"),checked:g,onChange:C,disabled:!r||0===a.length}),"
      "g&&a.length>0&&(0,i.jsx)(c.m,{strClassName:K().TopGap+\" MSCXNoBottomGap\",rgOptions:d,"
      "selectedOption:t.strCompatToolName,onChange:e=>SteamClient.Apps.SpecifyCompatTool"
      "(t.unAppID,e.data)})]})", 1 },
    // Compatibility page container
    { "Rt=(0,a.PA)(e=>(0,i.jsxs)(c.nB,{children:[(0,i.jsx)(\"div\",{className:K().HiddenIfNotLast,"
      "children:(0,A.we)(\"#AppProperties_CompatibilityNoOptions\")}),(0,i.jsx)(It,{...e}),"
      "(0,i.jsx)(xt,{...e})]}));",
      NP_CX_OPTIONS_COMPONENT
      "Rt=(0,a.PA)(e=>(0,i.jsxs)(c.nB,{children:[(0,i.jsx)(\"div\",{className:K().HiddenIfNotLast,"
      "children:(0,A.we)(\"#AppProperties_CompatibilityNoOptions\")}),(0,i.jsx)(It,{...e}),"
      "(0,i.jsx)(xt,{...e}),(0,i.jsx)(MSCXOpts,{...e})]}));", 1 },
    { "get is_invalid_os_type(){return this.most_available_per_client_data.is_invalid_os_type}",
      "get is_invalid_os_type(){return false}", 1 },
    // Reminder banner for 32 bit Mac games
    { "s.is_invalid_os_type&&(0,n.jsx)(U,{})",
      "!s.local_per_client_data?.installed&&"
      "s.most_available_per_client_data?.is_invalid_os_type&&(0,n.jsx)(U,{})", 1 },
    { "(0,h.we)(\"#GameList_Entry_Invalid_OSType2\")",
      NP_STEAMGPTK_HINT, 1 },
};

// Support for new compatibility tab UI in the Steam beta
static const np_gate_t g_gates_selecttool[] = {
    // AppProperties Compatibility tab
    { "(0," NP_C1 ".CI)()&&" NP_C2 ".push({title:(0," NP_C3 ".we)"
      "(\"#AppProperties_CompatibilityPage\")",
      "true&&" NP_C2 ".push({title:(0," NP_C3 ".we)"
      "(\"#AppProperties_CompatibilityPage\")", 2 },
    // Settings page Compatibility entry.
    { "Compatibility:{visible:" NP_C1 "&&(0," NP_C2 ".CI)(),title:",
      "Compatibility:{visible:" NP_C1 "&&true,title:", 1 },
    { "function " NP_C1 "(" NP_C2 "){return(0," NP_C3 ".jsxs)(" NP_C4 ".XY,{label:(0," NP_C5 ".we)"
      "(\"#Settings_SteamPlay_SteamPlay\"),children:[(0," NP_C3 ".jsx)(" NP_C6 ",{details:" NP_C2 ".details}),"
      "(0," NP_C3 ".jsx)(" NP_C7 ".G,{setting:\"compat_show_all_tools\",label:(0," NP_C5 ".we)"
      "(\"#Settings_SteamPlay_ShowAll\"),feature:" NP_C8 ".OK})]})}",
      NP_CX_OPTIONS_STATEMENT
      "function " NP_C1 "(" NP_C2 "){return(0," NP_C3 ".jsxs)(" NP_C3 ".Fragment,{children:["
      "(0," NP_C3 ".jsxs)(" NP_C4 ".XY,{label:(0," NP_C5 ".we)"
      "(\"#Settings_SteamPlay_SteamPlay\"),children:[(0," NP_C3 ".jsx)(" NP_C6 ",{details:" NP_C2 ".details}),"
      "(0," NP_C3 ".jsx)(" NP_C7 ".G,{setting:\"compat_show_all_tools\",label:(0," NP_C5 ".we)"
      "(\"#Settings_SteamPlay_ShowAll\"),feature:" NP_C8 ".OK})]}),"
      "(0," NP_C3 ".jsx)(MSCXOpts,{details:" NP_C2 ".details})]})}", 1 },
    { "get is_invalid_os_type(){return this.most_available_per_client_data.is_invalid_os_type}",
      "get is_invalid_os_type(){return false}", 1 },
    // Reminder banner for 32 bit Mac games
    { NP_C1 ".is_invalid_os_type&&(0," NP_C2 ".jsx)(" NP_C3 ",{})",
      "!" NP_C1 ".local_per_client_data?.installed&&"
      NP_C1 ".most_available_per_client_data?.is_invalid_os_type&&"
      "(0," NP_C2 ".jsx)(" NP_C3 ",{})", 1 },
    { "(0," NP_C1 ".we)(\"#GameList_Entry_Invalid_OSType2\")",
      NP_STEAMGPTK_HINT, 1 },
};

// Steam beta 1795048523, adapted from NotProton cfad0ba.
static const np_gate_t g_gates_selecttool_ui[] = {
    { NP_C1 "()&&" NP_C2 ".push({title:" NP_C3 "(`#AppProperties_CompatibilityPage`)",
      "true&&" NP_C2 ".push({title:" NP_C3 "(`#AppProperties_CompatibilityPage`)", 2 },
    { "Compatibility:{visible:" NP_C1 "&&" NP_C2 "(),title:",
      "Compatibility:{visible:" NP_C1 "&&true,title:", 1 },
    { "function " NP_C1 "(" NP_C2 "){return(0," NP_C3 ".jsxs)(" NP_C4 ",{label:" NP_C5
      "(`#Settings_SteamPlay_SteamPlay`),children:[(0," NP_C3 ".jsx)(" NP_C6 ",{details:" NP_C2 ".details}),"
      "(0," NP_C3 ".jsx)(" NP_C7 ",{setting:`compat_show_all_tools`,label:" NP_C5
      "(`#Settings_SteamPlay_ShowAll`),feature:7})]})}",
      NP_CX_OPTIONS_STATEMENT_UI
      "function " NP_C1 "(" NP_C2 "){return(0," NP_C3 ".jsxs)(" NP_C3 ".Fragment,{children:["
      "(0," NP_C3 ".jsxs)(" NP_C4 ",{label:" NP_C5
      "(`#Settings_SteamPlay_SteamPlay`),children:[(0," NP_C3 ".jsx)(" NP_C6 ",{details:" NP_C2 ".details}),"
      "(0," NP_C3 ".jsx)(" NP_C7 ",{setting:`compat_show_all_tools`,label:" NP_C5
      "(`#Settings_SteamPlay_ShowAll`),feature:7})]}),"
      "(0," NP_C3 ".jsx)(MSCXOpts,{details:" NP_C2 ".details})]})}", 1 },
    { "get is_invalid_os_type(){return this.most_available_per_client_data.is_invalid_os_type}",
      "get is_invalid_os_type(){return false}", 1 },
    { NP_C1 ".is_invalid_os_type&&(0," NP_C2 ".jsx)(" NP_C3 ",{})",
      "!" NP_C1 ".local_per_client_data?.installed&&"
      NP_C1 ".most_available_per_client_data?.is_invalid_os_type&&"
      "(0," NP_C2 ".jsx)(" NP_C3 ",{})", 1 },
    { NP_C1 "(`#GameList_Entry_Invalid_OSType2`)",
      NP_STEAMGPTK_HINT, 1 },
};

static const np_gate_t g_fixes[] = {
    { "(\"#AddNonSteam_Filter_Exe_MacOS\"),rFilePatterns:[\"*.app\"]",
      "(\"#AddNonSteam_Filter_Exe_MacOS\"),rFilePatterns:[\"*.app\",\"*.exe\"]", 1 },
    { "{strFileTypeName:\"Image Files (*.tga,*.png)\",rFilePatterns:[\"*.tga\",\"*.png\"]}",
      "{strFileTypeName:\"Image Files (*.tga,*.png,*.exe)\","
      "rFilePatterns:[\"*.tga\",\"*.png\",\"*.exe\"]}", 1 },
    { "(`#AddNonSteam_Filter_Exe_MacOS`),rFilePatterns:[`*.app`]",
      "(`#AddNonSteam_Filter_Exe_MacOS`),rFilePatterns:[`*.app`,`*.exe`]", 1 },
    { "{strFileTypeName:`Image Files (*.tga,*.png)`,rFilePatterns:[`*.tga`,`*.png`]}",
      "{strFileTypeName:`Image Files (*.tga,*.png,*.exe)`,rFilePatterns:[`*.tga`,`*.png`,`*.exe`]}", 1 },
    // Workaround for a Steam UI bug that causes the top bar to briefly flash after startup.
    { "(\"small_mode\")," NP_C1 "=!" NP_C2 "||" NP_C3 "," NP_C4 "=" NP_C1 "," NP_C5 "=200,",
      "(\"small_mode\")," NP_C1 "=!" NP_C2 "||" NP_C3 "," NP_C4 "=!!0," NP_C5 "=200,", 1 },
    { "(`small_mode`)," NP_C1 "=!" NP_C2 "||" NP_C3 "," NP_C4 "=" NP_C1 "," NP_C5 "=200,",
      "(`small_mode`)," NP_C1 "=!" NP_C2 "||" NP_C3 "," NP_C4 "=!!0," NP_C5 "=200,", 1 },
};
#define NP_FIX_COUNT (sizeof(g_fixes) / sizeof(g_fixes[0]))

typedef struct {
    const char     *name;
    const char     *probe;
    const np_gate_t *gates;
    size_t          count;
} np_ui_shape_t;

static const np_ui_shape_t g_shapes[] = {
    { NP_SHAPE_FORCETOOL,  "#AppProperties_CompatilibityForceTool",
      g_gates_forcetool,  sizeof(g_gates_forcetool) / sizeof(g_gates_forcetool[0]) },
    { NP_SHAPE_SELECTTOOL, "\"#AppProperties_Compat_SelectTool\"",
      g_gates_selecttool, sizeof(g_gates_selecttool) / sizeof(g_gates_selecttool[0]) },
    { NP_SHAPE_SELECTTOOL, "`#AppProperties_Compat_SelectTool`",
      g_gates_selecttool_ui, sizeof(g_gates_selecttool_ui) / sizeof(g_gates_selecttool_ui[0]) },
};
#define NP_SHAPE_COUNT (sizeof(g_shapes) / sizeof(g_shapes[0]))

static int has_suffix(const char *s, const char *suf) {
    size_t ls = strlen(s), lf = strlen(suf);
    return ls >= lf && memcmp(s + ls - lf, suf, lf) == 0;
}

static const char *inside_steamui(const char *path) {
    const char *at = strstr(path, "/steamui/");
    if (at)
        return at + sizeof("/steamui/") - 1;
    if (strncmp(path, "steamui/", sizeof("steamui/") - 1) == 0)
        return path + sizeof("steamui/") - 1;
    return NULL;
}

int np_webpatch_should_patch(const char *path) {
    if (!path || !has_suffix(path, ".js"))
        return 0;
    const char *rest = inside_steamui(path);
    if (!rest)
        return 0;
    return strncmp(rest, "localization/", sizeof("localization/") - 1) != 0
        && strncmp(rest, "libraries/", sizeof("libraries/") - 1) != 0;
}

char *np_webpatch_transform(const uint8_t *src, size_t src_len, size_t *out_len,
                            const char **out_shape) {
    const char *s = (const char *)src;

    if (out_shape)
        *out_shape = NULL;

    const np_ui_shape_t *shape = NULL;
    for (size_t i = 0; i < NP_SHAPE_COUNT; i++) {
        if (count_matches(s, src_len, g_shapes[i].probe) == 0)
            continue;
        if (shape) {
            NP_WARN("webpatch: chunk carries both the '%s' and '%s' compat UI, "
                    "refusing to guess which one renders", shape->name, g_shapes[i].name);
            return NULL;
        }
        shape = &g_shapes[i];
    }
    int    fix_on[NP_FIX_COUNT];
    size_t fix_live = 0;
    for (size_t f = 0; f < NP_FIX_COUNT; f++) {
        size_t n = count_matches(s, src_len, g_fixes[f].find);
        fix_on[f] = n == (size_t)g_fixes[f].expect;
        if (fix_on[f]) { fix_live++; continue; }
        if (n)
            NP_WARN("webpatch: fix %zu expected %d occurrence(s), found %zu; "
                    "leaving it alone", f, g_fixes[f].expect, n);
    }

    if (!shape && !fix_live)
        return NULL;   // Not the part carrying the compat UI.

    if (shape) {
        if (out_shape)
            *out_shape = shape->name;

        int drifted = 0;
        for (size_t g = 0; g < shape->count; g++) {
            size_t n = count_matches(s, src_len, shape->gates[g].find);
            if (n != (size_t)shape->gates[g].expect) {
                NP_WARN("webpatch: [%s] gate %zu expected %d occurrence(s), found %zu",
                        shape->name, g, shape->gates[g].expect, n);
                drifted = 1;
            }
        }
        if (drifted) {
            NP_ERR("webpatch: [%s] compat UI left unpatched, a Steam update moved the "
                   "anchors", shape->name);
            return NULL;
        }
    }

    np_out_t out = {0};
    np_cap_t caps[NP_CAP_MAX];
    for (size_t i = 0; i < src_len; ) {
        const np_gate_t *hit = NULL;
        size_t used = 0;
        for (size_t g = 0; shape && g < shape->count; g++) {
            used = match_at(s, src_len, i, shape->gates[g].find, caps);
            if (used) { hit = &shape->gates[g]; break; }
        }
        for (size_t f = 0; !hit && f < NP_FIX_COUNT; f++) {
            if (!fix_on[f]) continue;
            used = match_at(s, src_len, i, g_fixes[f].find, caps);
            if (used) { hit = &g_fixes[f]; break; }
        }
        int ok = hit ? out_expand(&out, hit->replace, caps)
                     : out_put(&out, s + i, 1);
        if (!ok) { free(out.buf); return NULL; }
        i += hit ? used : 1;
    }

    if (!out_reserve(&out, 0)) { free(out.buf); return NULL; }
    out.buf[out.len] = '\0';
    *out_len = out.len;
    NP_LOG("webpatch: [%s] %zu gates, %zu fixes applied",
           shape ? shape->name : "no compat UI", shape ? shape->count : 0, fix_live);
    return out.buf;
}
