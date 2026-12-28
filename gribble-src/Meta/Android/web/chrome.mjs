import fs from 'node:fs';

// Keep Android's settings picker and surface colors tied to the same Qt definitions.
export function exportChrome(output, settings) {
    const qt = fs.readFileSync('../../../UI/Qt/Theme.cpp','utf8');
    const presets = fs.readFileSync('../../../Libraries/LibWebCommon/WebView/ColorTheme.h','utf8');
    const themes = [...settings.matchAll(/name="color-theme" value="([^"]+)" aria-label="([^"]+)"/g)]
        .map(([,key,label]) => {
            if (key === 'open-clank') return {key,label,color:'#f6be48'};
            const name = key[0].toUpperCase()+key.slice(1);
            const row = presets.split('case ColorTheme::'+name+':')[1]?.split('case ColorTheme::')[0];
            const fields = row?.match(/return ThemePreset \{ (.+) \};/)?.[1];
            if (!fields) throw Error('Missing browser preset '+key);
            const [dark,page,fg,panel,border,color,ink,link,pattern,effect,intensity] =
                JSON.parse('['+fields.replace(/0x([a-f0-9]{6})/gi,'"#$1"').replace('"sv','"')+']');
            return {key,label,color,dark,page,fg,panel,border,ink,link,pattern,effect,intensity};
        });
    if (themes.length !== presets.match(/return ThemePreset/g).length+1) throw Error('Incomplete theme picker');
    const bases = {};
    for (const prefix of ['', 'open_clank_']) for (const mode of ['light','dark']) {
        const base = prefix+mode;
        const colors = {};
        for (const [type,roles] of [['chrome','strip toolbar sidebar field field_focused text muted icon disabled hover separator divider'],['panel','surface page']]) {
            const body = qt.split(' const '+base+'_'+type+' {')[1].split('};')[0];
            for (const role of roles.split(' ')) {
                const raw = body.split('.'+role+' = ')[1].split('\n')[0];
                const hex = raw.match(/^rgb\(0x([\da-f]{6})\)/i)?.[1];
                const rgba = raw.match(/^rgba\(([^)]+)\)/)?.[1].split(',').map(Number);
                if (hex) colors[role] = '#'+hex;
                else if (rgba?.length === 4) colors[role] = '#'+[Math.round(255*rgba[3]),...rgba.slice(0,3)]
                    .map(c => c.toString(16).padStart(2,'0')).join('');
                else throw Error('Check '+base+' '+role);
            }
        }
        bases[base] = colors;
    }
    fs.writeFileSync(output+'/chrome.json',JSON.stringify({themes,bases}));
}
