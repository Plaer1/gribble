import {exportChrome} from "./chrome.mjs";
import {STANDARD_EMOJI_FILES} from '../../../Base/res/ladybird/about-pages/newtab/emoji-catalog.js';
import {exportCatalog} from "./catalog.mjs";
import fs from 'node:fs';
import {build} from 'esbuild';
import {BACKGROUND_EFFECT_CONTROLS as controls, getBackgroundControls} from '../../../Base/res/ladybird/about-pages/background-controls.js';
const output = process.argv[2];
const desktop = '../../../Base/res/ladybird/about-pages';
const settings = fs.readFileSync(desktop + '/settings.html','utf8');
const picker = settings.split('<select id="new-tab-background-pattern">')[1].split('</select>')[0];
const patterns = [...picker.matchAll(/<option value="([^"]+)"(?: hidden)?>([^<]+)/g)].map(([,key,title]) => ({
    key,title,controls:controls[key] || [],defaults:getBackgroundControls(key,{})
}));
if (patterns.length !== 19) throw Error('Check desktop background catalog');
fs.mkdirSync(output,{recursive:true});
exportCatalog(output);
exportChrome(output, settings);
fs.writeFileSync(output+'/patterns.json',JSON.stringify(patterns));
fs.cpSync(desktop+'/../dark-appearance',output+'/dark-appearance',{recursive:true});
for (const file of ['LICENSE.open-clank','PROVENANCE.md','emoji-assets/ATTRIBUTION.md','emoji-assets/twemoji/LICENSE-GRAPHICS','emoji-assets/twemoji/ATTRIBUTION.md'])
    if (fs.existsSync(desktop+'/newtab/'+file)) fs.copyFileSync(desktop+'/newtab/'+file, output+'/'+file.replaceAll('/','-'));
fs.copyFileSync('node_modules/darkreader/LICENSE',output+'/darkreader-LICENSE');
const artwork = desktop+'/newtab/emoji-assets/';
const sprite = (file,type) => 'data:image/'+type+';base64,'+fs.readFileSync(artwork+file).toString('base64');
const images = {
    twemoji: Object.fromEntries(STANDARD_EMOJI_FILES.map(file => [file,sprite(file,'svg+xml')])),
    kitchen: process.argv[3] === 'twemoji' ? [] : fs.readdirSync(artwork+'kitchen').filter(file=>file.endsWith('.webp')).sort()
        .map(file => sprite('kitchen/'+file,'webp')),
};
fs.writeFileSync(output+'/sprites.json', JSON.stringify(images));
// Desynchronized canvases sometimes stay blank under Compose overlays.
// Adapt only the dashboard canvas when packaging for Android.
const webViewCanvas = {name:'android-canvas',setup(builder) {
    builder.onLoad({filter:/newtab\/effects\.js$/}, ({path}) => {
        // Website roots may still declare data-theme="light" after darkening.
        // Gribble owns the scene host and provides its explicit palette.
        const detect = 'function themeIsLight(host, documentObject) {';
        const source = fs.readFileSync(path,'utf8');
        if (!source.includes(detect)) throw Error('Review dashboard theme detection');
        const contents = source.replace('desynchronized: true','desynchronized: false')
            .replace(detect, detect + " if (host?.dataset?.theme === 'dark') return false;");
        return {contents,loader:'js'};
    });
}};
for (const entry of ['scene','paint','weather']) {
    await build({entryPoints:[entry+'.mjs'],outfile:output+'/'+entry+'.js',bundle:true,format:'iife',minify:true,target:'chrome110',plugins:[webViewCanvas]});
}

// Use the same selector heuristics and declarations as the desktop pickers.
// The Android UI owns the gesture, review and commit. No JS bridge is exposed.
const cosmeticSources = fs.readFileSync('../../../Libraries/LibWeb/ContentBlocking/CosmeticScripts.cpp','utf8');
const evaluator = cosmeticSources.match(/procedural_filter_evaluator_source = R"~~~\(([\s\S]*?)\)~~~"sv;/);
if (!evaluator) throw Error('Check desktop procedural filter source');
fs.writeFileSync(output+'/procedural-filters.js',evaluator[1]);
const runtime = cosmeticSources.split('StringView const element_picker_source =')[1];
const extract = (from,to) => {
    const start = runtime.indexOf(from);
    const end = runtime.indexOf(to,start);
    if (start < 0 || end <= start) throw Error('Check desktop picker source');
    return runtime.slice(start,end);
};
const select = extract('const escape =','const host =') + extract('const simpleSelector =','const updatePreview =');
const styles = fs.readFileSync('../../../Libraries/LibWebView/Settings.cpp','utf8');
const declarations = Object.fromEntries(['background','invert'].map(key =>
    [key,styles.split('site_element_'+key+'_css = "')[1].split('"sv;')[0]]));
const media = styles.split('constexpr auto media = "')[1].split('"sv;')[0];
if (!media.startsWith(':is(') || !select.includes('selectorFor')) throw Error('Check desktop element styles');
fs.writeFileSync(output+'/element-styles.json',JSON.stringify({...declarations,media}));
fs.writeFileSync(output+'/element-hit.js',`(x,y) => {
    const root = document.documentElement;
    const isOverlay = () => false;
    ${select}
    const viewport = window.visualViewport;
    const el = document.elementFromPoint(viewport.offsetLeft + x*viewport.width, viewport.offsetTop + y*viewport.height);
    if (!el || el === root || el === document.body) return null;
    const path = [];
    for (let node = el; node && node !== document.body && node !== root && path.length < 6; node = node.parentElement) {
        const selector = selectorFor(node);
        if (!selector || selector.length > 1024) break;
        path.push([selector,matchesFor(selector).length]);
    }
    return path;
}`);
