import fs from 'node:fs';
import {domainToASCII} from 'node:url';

const root = '../../../Base/res/ladybird/content-blocking/';
const read = name => JSON.parse(fs.readFileSync(root+name,'utf8'));
function address(raw) {
    try {
        const url = new URL(raw);
        if (url.protocol !== 'https:' || url.username || url.password) return;
        url.hash = '';
        return url.href;
    } catch { return; }
}
function category(text) {
    for (const [match,group] of [['cookie','Cookies'],['social','Social'],['privacy','Privacy'],
        ['malware','Malware'],['malicious','Malware'],['badware','Malware'],['unbreak','Unbreak'],
        ['quick-fixes','Unbreak'],['annoyance','Annoyances'],['multipurpose','Multipurpose'],['ad','Ads']])
        if (text.toLowerCase().includes(match)) return group;
    return 'Other';
}
export function exportCatalog(output) {
    const psl = fs.readFileSync("../../../Libraries/LibFetch/Rust/vendor/adblock-0.14.0/src/url_parser/public_suffix_list.dat","utf8");
    const ascii = psl.split(/\r?\n/).map(line => {
        if (!line || line.startsWith("//")) return line;
        const prefix = line.startsWith("!") ? "!" : line.startsWith("*.") ? "*." : "";
        return prefix+domainToASCII(line.slice(prefix.length));
    });
    fs.writeFileSync(output+'/filter-suffixes.dat',ascii.join("\n"));
    const pack = read('redirect-resources.json');
    pack.resources.push(...read('scriptlet-resources.json').resources);
    fs.writeFileSync(output+'/filter-resources.json',JSON.stringify(pack));
    fs.copyFileSync(root+'redirect-resources-ublock-origin-LICENSE.txt',output+'/redirect-resources-ublock-origin-LICENSE.txt');
    const entries = [];
    function add(title, group, owner, candidates, recommended) {
        const urls = [...new Set(candidates.map(address).filter(Boolean))];
        if (!title || !urls.length) return;
        const owners = new Set([owner]);
        for (let i=entries.length-1;i>=0;i--) {
            const previous = entries[i];
            if (!previous.urls.some(u=>urls.includes(u))) continue;
            for (const u of previous.urls) if (!urls.includes(u)) urls.push(u);
            for (const source of previous.owners) owners.add(source);
            if (group!==previous.group) group = 'Multipurpose';
            recommended ||= previous.recommended;
            entries.splice(i,1);
        }
        entries.push({title, group, owners:[...owners], urls, recommended});
    }
    for (const list of read('brave-catalog.json')) {
        for (const source of list.sources||[]) {
            const title = source.title || list.title;
            add(title, list.langs?.length ? 'Language' : category(title+' '+list.desc),'Brave',[source.url],
                source.format === 'Standard' && list.default_enabled === true);
        }
    }
    for (const [id,list] of Object.entries(read('ublock-assets.json'))) {
        if (list.content!=='filters' || ![list.contentURL].flat().some(address)) continue;
        const group = list.lang || list.group==='regions' ? 'Language' :
            id==='ublock-filters' ? 'Ads' : category([list.group2,id,list.group].join(' '));
        // Keep the backstop in WebView::Settings::is_default_subscription.
        const core = ['easylist','easyprivacy','ublock-filters','ublock-badware',
            'ublock-privacy','ublock-unbreak','ublock-quick-fixes'];
        const recommended = core.includes(id) || (!list.off && (list.group === 'default' || !!list.preferred));
        const urls = [list.contentURL,list.cdnURLs].flat();
        if (id === 'easylist') urls.push('https://easylist.to/easylist/easylist.txt');
        add(list.title,group,'uBO',urls,recommended);
    }
    if (!entries.some(e=>e.title==='EasyList')) throw Error('Missing EasyList catalog entry');
    fs.writeFileSync(output+'/subscriptions.json',JSON.stringify(entries.sort((a,b)=>a.title.localeCompare(b.title,'en'))));
    for (const name of ['README.txt','provenance.json','brave-adblock-resources-LICENSE.txt','ublock-origin-LICENSE.txt'])
        fs.copyFileSync(root+name,output+'/subscriptions-'+name);
}
