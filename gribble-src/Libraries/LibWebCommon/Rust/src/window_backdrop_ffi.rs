/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use crate::rust_panic::abort_on_panic;
use crate::window_backdrop::{BackdropOptions, BackdropSprite, SpriteDrawC, WindowBackdropScene};

/// Create an owned particle scene using sanitized Appearance options.
#[unsafe(no_mangle)]
pub extern "C" fn window_backdrop_create_scene(
    options: BackdropOptions,
    count: usize,
    sprite_count: usize,
) -> *mut WindowBackdropScene {
    abort_on_panic(|| {
        if count == 0 || sprite_count == 0 {
            return core::ptr::null_mut();
        }
        Box::into_raw(Box::new(WindowBackdropScene::new(options, count, sprite_count)))
    })
}

/// Destroy a scene created by window_backdrop_create_scene.
///
/// # Safety
///
/// A non-null scene must be valid and uniquely owned by the caller.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn window_backdrop_destroy_scene(scene: *mut WindowBackdropScene) {
    abort_on_panic(|| {
        if !scene.is_null() {
            // SAFETY: caller returns ownership of the same allocation.
            drop(unsafe { Box::from_raw(scene) });
        }
    });
}

/// Write up to out_len sprite draws, with persistent motion only when advance is true.
///
/// # Safety
///
/// A non-null scene must be exclusively borrowed, sprites readable for sprite_count
/// elements, and out writable for out_len elements. The allocations must not overlap.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn window_backdrop_sprite_draws(
    scene: *mut WindowBackdropScene,
    time: f64,
    advance: bool,
    sprites: *const BackdropSprite,
    sprite_count: usize,
    out: *mut SpriteDrawC,
    out_len: usize,
) -> usize {
    abort_on_panic(|| {
        if scene.is_null() || sprites.is_null() || out.is_null() || sprite_count == 0 || out_len == 0 {
            return 0;
        }
        // SAFETY: the caller keeps these allocations alive and exclusive where required.
        let (scene, sprites, out) = unsafe {
            (
                &mut *scene,
                core::slice::from_raw_parts(sprites, sprite_count),
                core::slice::from_raw_parts_mut(out, out_len),
            )
        };
        scene.draw(time, advance, sprites, out)
    })
}
