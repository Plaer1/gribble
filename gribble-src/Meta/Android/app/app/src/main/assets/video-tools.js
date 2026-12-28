// Invoked explicitly in the current page. The original video owns audio and decoding.
function videoTools(options) {
    const old = document.querySelector('dialog[data-gribble-video]');
    if (old?.open) { old.close(); return 'ok'; }
    const video = Array.from(document.querySelectorAll('video'))
        .filter(v => !v.paused && !v.ended && v.readyState >= 2 && v.clientWidth && v.clientHeight)
        .sort((a,b) => b.clientWidth*b.clientHeight - a.clientWidth*a.clientHeight)[0];
    if (!video) return 'missing';
    if (video.mediaKeys || video.videoWidth*video.videoHeight > 1920*1080 ||
        !video.requestVideoFrameCallback || document.fullscreenElement) return 'unsupported';

    const dialog = document.createElement('dialog');
    dialog.dataset.gribbleVideo = '';
    dialog.style.cssText = 'margin:auto;padding:0;border:0;background:black;color:white;width:100vw;height:100dvh;max-width:none;max-height:none;overflow:hidden';
    const canvas = document.createElement('canvas');
    canvas.style.cssText = 'width:100%;height:100%;display:block;object-fit:contain';
    const gl = canvas.getContext('webgl2',{alpha:false,antialias:false,depth:false,powerPreference:'low-power'});
    if (!gl) return 'unsupported';
    let callback, pending, stopped = false, previous = 0, lastTime, lastDisplay;
    const events = new AbortController();
    let layout;
    function stop() {
        if (stopped) return;
        stopped = true;
        events.abort();
        clearTimeout(pending);
        video.cancelVideoFrameCallback(callback);
        for (const event of ['ended','emptied','error','encrypted','resize']) video.removeEventListener(event,stop);
        document.removeEventListener('visibilitychange',stop);
        window.removeEventListener('resize',layout);
        dialog.remove();
        gl.getExtension('WEBGL_lose_context')?.loseContext();
    }
    function resize() {
        const scale = Math.min(innerWidth*devicePixelRatio/video.videoWidth,
            innerHeight*devicePixelRatio/video.videoHeight, 2, Math.sqrt(2304000/(video.videoWidth*video.videoHeight)));
        canvas.width = Math.max(1,Math.round(video.videoWidth*scale));
        canvas.height = Math.max(1,Math.round(video.videoHeight*scale));
        gl.viewport(0,0,canvas.width,canvas.height);
    }
    try {
        const program = gl.createProgram();
        function shader(type,source) {
            const s = gl.createShader(type);
            gl.shaderSource(s,source);
            gl.compileShader(s);
            if (!gl.getShaderParameter(s,gl.COMPILE_STATUS)) throw Error('shader');
            gl.attachShader(program,s);
            gl.deleteShader(s);
        }
        shader(gl.VERTEX_SHADER,`#version 300 es
        out vec2 uv;
        void main(){
            vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
            uv=vec2(p.x,1.-p.y);
            gl_Position=vec4(p*2.-1.,0.,1.);
        }`);
        shader(gl.FRAGMENT_SHADER,`#version 300 es
        precision highp float;
        in vec2 uv;
        out vec4 color;
        uniform sampler2D currentFrame,previousFrame;
        uniform bool sharpen,blendFrames;
        void main(){
            vec3 c=texture(currentFrame,uv).rgb;
            if(blendFrames){
                vec3 p=texture(previousFrame,uv).rgb;
                // Avoid double images across hard cuts.
                c=mix(c,p,.5*(1.-smoothstep(.35,.85,length(c-p))));
            }else if(sharpen){
                vec2 d=1./vec2(textureSize(currentFrame,0));
                vec3 a=texture(currentFrame,uv+vec2(d.x,0)).rgb;
                vec3 b=texture(currentFrame,uv-vec2(d.x,0)).rgb;
                vec3 f=texture(currentFrame,uv+vec2(0,d.y)).rgb;
                vec3 g=texture(currentFrame,uv-vec2(0,d.y)).rgb;
                c=clamp(c+.16*(4.*c-a-b-f-g),min(c,min(min(a,b),min(f,g))),max(c,max(max(a,b),max(f,g))));
            }
            color=vec4(c,1.);
        }`);
        gl.linkProgram(program);
        if (!gl.getProgramParameter(program,gl.LINK_STATUS)) throw Error('program');
        gl.useProgram(program);
        const uniform = name => gl.getUniformLocation(program,name);
        const current = uniform('currentFrame'), prior = uniform('previousFrame');
        const sharp = uniform('sharpen'), blend = uniform('blendFrames');
        for (let i=0;i<2;i++) {
            gl.activeTexture(gl.TEXTURE0+i);
            gl.bindTexture(gl.TEXTURE_2D,gl.createTexture());
            for (const key of [gl.TEXTURE_WRAP_S,gl.TEXTURE_WRAP_T]) gl.texParameteri(gl.TEXTURE_2D,key,gl.CLAMP_TO_EDGE);
            gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,gl.LINEAR);
            gl.texImage2D(gl.TEXTURE_2D,0,gl.RGBA,1,1,0,gl.RGBA,gl.UNSIGNED_BYTE,null);
        }
        function upload() {
            gl.activeTexture(gl.TEXTURE0+previous);
            gl.texImage2D(gl.TEXTURE_2D,0,gl.RGBA,gl.RGBA,gl.UNSIGNED_BYTE,video);
            if (gl.getError() !== gl.NO_ERROR) throw Error('unreadable');
            gl.uniform1i(current,previous);
            gl.uniform1i(prior,1-previous);
            previous=1-previous;
        }
        function draw(mid) {
            if (stopped) return;
            gl.uniform1i(sharp, options.sharp && canvas.width>video.videoWidth ? 1 : 0);
            gl.uniform1i(blend,mid ? 1 : 0);
            gl.drawArrays(gl.TRIANGLES,0,3);
        }
        function frame(now,meta) {
            if (stopped) return;
            if (!video.isConnected || video.mediaKeys) return stop();
            clearTimeout(pending);
            try { upload(); } catch { stop(); return; }
            const dt = meta.expectedDisplayTime-lastDisplay;
            const delta = meta.mediaTime-lastTime;
            const hz = Math.min(options.hz,options.limit || options.hz);
            const generate = options.blend && delta>0 && delta<.1 && dt>=2000/hz-1 &&
                dt<=70 && now-meta.expectedDisplayTime<dt/4 && !video.seeking && !video.paused;
            draw(generate);
            if (generate) pending=setTimeout(()=>draw(false),dt/2);
            lastTime=meta.mediaTime;
            lastDisplay=meta.expectedDisplayTime;
            callback=video.requestVideoFrameCallback(frame);
        }
        layout = () => { resize(); draw(false); };
        resize();
        upload();
        draw(false);
        // Keep the page player in charge of sound. Only draw into this temporary viewport.
        const controls=document.createElement('div');
        controls.style.cssText='position:absolute;bottom:12px;right:12px;display:flex;gap:8px';
        function button(label,action) {
            const b=document.createElement('button');
            b.style.cssText='background:#24272c;color:#fff2d9;border:1px solid #ffbb44;border-radius:6px;font:16px sans-serif;padding:12px';
            b.textContent=label;
            b.onclick=action;
            controls.append(b);
            return b;
        }
        const position=document.createElement('input');
        position.type='range';
        position.min='0';
        position.step='0.1';
        position.setAttribute('aria-label',options.seek);
        position.style.cssText='width:min(35vw,240px);accent-color:#ffbb44';
        controls.append(position);
        function progress() {
            position.hidden=!Number.isFinite(video.duration);
            if (!position.hidden) {
                position.max=video.duration;
                if (!position.matches(':active')) position.value=video.currentTime;
            }
            toggle.textContent=video.paused ? options.play : options.pause;
        }
        position.onchange=()=>{ video.currentTime=Number(position.value); };
        const toggle=button(options.pause,async ()=>{
            if(video.paused) await video.play(); else video.pause();
            toggle.textContent=video.paused ? options.play : options.pause;
        });
        button(options.exit,stop);
        progress();
        video.addEventListener('timeupdate',progress,{signal:events.signal});
        dialog.append(canvas,controls);
        const detached = new MutationObserver(() => { if (!dialog.isConnected) stop(); });
        events.signal.addEventListener('abort', () => detached.disconnect());
        detached.observe(document.body, {childList:true});
        document.body.append(dialog);
        dialog.onclose=stop;
        dialog.showModal();
        canvas.addEventListener('webglcontextlost',stop);
        for (const event of ['ended','emptied','error','encrypted','resize']) video.addEventListener(event,stop);
        document.addEventListener('visibilitychange',stop);
        window.addEventListener('resize',layout);
        callback=video.requestVideoFrameCallback(frame);
        return 'ok';
    } catch { stop(); return 'unsupported'; }
}
