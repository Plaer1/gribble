import {createDashboardEffect} from '../../../Base/res/ladybird/about-pages/newtab/effects.js';

// This bundle has no bridge to Android. Only the selected scene is passed
// to websites, never the site's profile or the user's list of exceptions.
globalThis.gribbleScene = (host, preferences, sprites, owned, fullKitchen = 0) => {
    const emojiPackCount = (owned && fullKitchen) || sprites?.kitchen?.length || 0;
    const loadEmojiImage = file => new Promise((resolve,reject) => {
        const seed = /^pack\/(\d+)\.webp$/.exec(file);
        const source = seed && sprites?.kitchen?.length
            ? sprites.kitchen[Number(seed[1]) % sprites.kitchen.length]
            : sprites?.twemoji?.[file];
        if (!source && !(owned && fullKitchen && seed)) return reject();
        const image = new Image();
        image.onload = () => resolve(image);
        if (owned && fullKitchen && seed) {
            image.onerror = () => {
                image.onerror = reject;
                if (source) image.src = source;
                else reject();
            };
            image.src = "https://scene.invalid/" + file;
        } else {
            image.onerror = reject;
            image.src = source;
        }
    });
    // The noninteractive backdrop never receives input focus. WebView still
    // suspends it on detachment and the renderer observes document visibility.
    const doc = owned ? new Proxy(document, {get(target,key){
        if (key === 'hasFocus') return () => true;
        const value = target[key];
        return typeof value === 'function' ? value.bind(target) : value;
    }}) : document;
    const reduce = preferences.lowMotion;
    return createDashboardEffect({host,preferences,documentObject:doc,loadEmojiImage,emojiPackCount,useWidgetObstacles:false,
        matchMedia: q => reduce && q.includes('reduced-motion') ? {matches:true} : matchMedia(q)});
};
