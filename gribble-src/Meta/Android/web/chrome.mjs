import fs from 'node:fs';

// Keep Android's settings picker and surface colors tied to the same Qt definitions.
export function exportChrome(output, settings) {
    const qt = fs.readFileSync('../../../UI/Qt/Theme.cpp','utf8');
    const number = key => Number(qt.split(key+' = ')[1].split('f;')[0]);
    const saturation = number('SURFACE_TINT_SATURATION');
    const ink = number('INK_TINT_SATURATION');
    const themes = [...settings.matchAll(/name="color-theme" value="([^"]+)" aria-label="([^"]+)"/g)]
        .map(([,key,label]) => {
            const name = key.split('-').map(word => word[0].toUpperCase()+word.slice(1)).join('');
            const definition = qt.split('case WebView::ColorTheme::'+name+':')[1]?.split('case WebView::')[0];
            const color = definition?.match(/from_base_color\(0x([\da-f]{6})\)/i)?.[1];
            if (!definition || (!color && key !== 'neutral')) throw Error('Check color theme '+key);
            const dark = definition.match(/definition\.dark_surface_saturation = ([\d.]+)f;/)?.[1];
            return {key,label,color:color ? '#'+color : null,dark:dark ? Number(dark) : saturation};
        });
    if (themes.length !== 11 || !saturation || !ink) throw Error('Check browser theme definitions');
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
    fs.writeFileSync(output+'/chrome.json',JSON.stringify({themes,bases,saturation,ink}));
}
