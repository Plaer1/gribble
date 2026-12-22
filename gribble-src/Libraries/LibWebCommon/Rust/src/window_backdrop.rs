/*
 * Emoji-drift particle layout adapted from Open Clank and UI/Qt/WindowBackdrop.cpp.
 * Copyright (c) 2026-present, the Ladybird developers.
 * Copyright (C) Open Clank contributors.
 * SPDX-License-Identifier: AGPL-3.0-only
 * See Base/res/ladybird/about-pages/newtab/LICENSE.open-clank.
 */

//! Persistent window emoji-drift geometry. Qt decodes and blits the sprites.

#[repr(C)]
#[derive(Clone, Copy)]
pub struct BackdropOptions {
    pub width: f64,
    pub height: f64,
    pub size: f64,
    pub speed: f64,
    pub speed_variation: f64,
    pub size_floor: f64,
    pub size_ceiling: f64,
    pub rotation_likelihood: f64,
    pub rotation_speed: f64,
    pub rotation_variation: f64,
    pub intensity_variation: f64,
    pub glow_likelihood: f64,
    pub scene_seed: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct BackdropSprite {
    pub aspect_ratio: f64,
    pub artwork: bool,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct SpriteDrawC {
    pub sprite: usize,
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
    pub rotation_deg: f64,
    pub opacity: f64,
    pub bright: bool,
}

struct Particle {
    origin_x: f64,
    origin_y: f64,
    heading_x: f64,
    heading_y: f64,
    phase: f64,
    amplitude: f64,
    speed: f64,
    sway_speed: f64,
    spin: f64,
    rotation: f64,
    radius: f64,
    opacity: f64,
    sprite: usize,
    bright: bool,
    departed: bool,
    arrivals: u32,
    reentered_at: Option<f64>,
}

pub struct WindowBackdropScene {
    width: f64,
    height: f64,
    particles: Vec<Particle>,
    noise_offset: f64,
}

fn noise(seed: f64) -> f64 {
    let value = (seed * 12.9898 + 78.233).sin() * 43758.5453;
    value - value.floor()
}

fn interior_coordinate(extent: f64, half_sprite: f64, random: f64) -> f64 {
    let inset = (extent * 0.5).min(half_sprite.max(32.0));
    inset + random * (extent - 2.0 * inset)
}

impl WindowBackdropScene {
    pub fn new(options: BackdropOptions, count: usize, sprite_count: usize) -> Self {
        let noise_offset = f64::from(options.scene_seed) / 65536.0;
        let mut particles = Vec::with_capacity(count);
        for i in 0..count {
            let seed = noise_offset + i as f64 * 47.0 + 11.0;
            let phase = noise(seed + 23.0) * std::f64::consts::TAU;
            let brightness = noise(seed + 31.0) < options.glow_likelihood;
            let speed_noise = noise(seed + 43.0) * 2.0 - 1.0;
            let motion_rate = 0.9 * options.speed * (1.0 + speed_noise * options.speed_variation * 0.9);
            let spin = if options.speed > 0.0 && noise(seed + 47.0) < options.rotation_likelihood {
                0.45 * options.rotation_speed
                    * (1.0 + (noise(seed + 53.0) * 2.0 - 1.0) * options.rotation_variation * 0.65)
                    * if noise(seed + 59.0) < 0.5 { -1.0 } else { 1.0 }
            } else {
                0.0
            };
            particles.push(Particle {
                origin_x: noise(seed) * options.width,
                origin_y: noise(seed + 5.0) * options.height,
                heading_x: phase.cos(),
                heading_y: phase.sin(),
                phase,
                amplitude: (3.0 + noise(seed + 29.0) * 9.0)
                    * options.size
                    * options.speed
                    * (1.0 + speed_noise * options.speed_variation * 0.65),
                speed: 7.5 * options.size * motion_rate,
                sway_speed: motion_rate,
                spin,
                rotation: noise(seed + 17.0) * std::f64::consts::TAU,
                radius: 9.0
                    * options.size
                    * (options.size_floor + (options.size_ceiling - options.size_floor) * noise(seed + 9.0))
                    / 100.0,
                opacity: ((1.0 + (noise(seed + 37.0) * 2.0 - 1.0) * 0.28 * options.intensity_variation)
                    * if brightness { 0.78 } else { 0.34 })
                .clamp(0.0, 1.0),
                sprite: i % sprite_count,
                bright: brightness,
                departed: false,
                arrivals: 0,
                reentered_at: None,
            });
        }
        Self {
            width: options.width,
            height: options.height,
            particles,
            noise_offset,
        }
    }

    pub fn draw(&mut self, time: f64, advance: bool, sprites: &[BackdropSprite], output: &mut [SpriteDrawC]) -> usize {
        let mut draw_count = 0;
        let mut reentered = false;
        for (i, particle) in self.particles.iter_mut().enumerate() {
            if draw_count == output.len() {
                break;
            }
            let Some(sprite) = sprites.get(particle.sprite) else {
                continue;
            };
            if particle.radius <= 0.0 || particle.opacity <= 0.0 {
                continue;
            }
            let height = (particle.radius * 2.3).max(8.0);
            let width = height * sprite.aspect_ratio;
            let motion_time = time - particle.reentered_at.unwrap_or(0.0);
            let travel = particle.speed * motion_time;
            let sway = motion_time * particle.sway_speed;
            let mut x = particle.origin_x
                + particle.heading_x * travel
                + (sway / (5.9 + (i % 7) as f64 * 0.34) + particle.phase).sin() * particle.amplitude;
            let mut y = particle.origin_y
                + particle.heading_y * travel
                + (sway / (7.0 + (i % 5) as f64 * 0.41) + particle.phase).cos() * particle.amplitude * 0.72;
            let rotation = particle.rotation + particle.spin * time;
            let (sin, cos) = rotation.sin_cos();
            // The Qt glow has a circular footprint spanning the sprite diagonal.
            let glow_radius = if sprite.artwork && particle.bright {
                width.hypot(height) * 0.5
            } else {
                0.0
            };
            let half_width = ((width * cos.abs() + height * sin.abs()) * 0.5).max(glow_radius);
            let half_height = ((width * sin.abs() + height * cos.abs()) * 0.5).max(glow_radius);
            if particle.departed {
                if !advance || reentered {
                    continue;
                }
                let seed = self.noise_offset + i as f64 * 67.0 + particle.arrivals as f64 * 97.0;
                let next_x = interior_coordinate(self.width, half_width, noise(seed + 7.0));
                let next_y = interior_coordinate(self.height, half_height, noise(seed + 13.0));
                particle.origin_x = next_x - particle.phase.sin() * particle.amplitude;
                particle.origin_y = next_y - particle.phase.cos() * particle.amplitude * 0.72;
                particle.departed = false;
                particle.arrivals = particle.arrivals.wrapping_add(1);
                particle.reentered_at = Some(time);
                x = next_x;
                y = next_y;
                reentered = true;
            } else if advance {
                let outside_x = x + half_width < 0.0 || x - half_width > self.width;
                let outside_y = y + half_height < 0.0 || y - half_height > self.height;
                if outside_x || outside_y {
                    if sprite.artwork {
                        particle.departed = true;
                    } else {
                        // Move a fully clipped fallback to the opposite edge.
                        // Keep its overshoot so wrap does not depend on frame cadence.
                        if outside_x {
                            let wrapped = (x + half_width).rem_euclid(self.width + 2.0 * half_width) - half_width;
                            particle.origin_x += wrapped - x;
                        }
                        if outside_y {
                            let wrapped = (y + half_height).rem_euclid(self.height + 2.0 * half_height) - half_height;
                            particle.origin_y += wrapped - y;
                        }
                    }
                    continue;
                }
            }
            let entry_opacity = particle
                .reentered_at
                .map_or(1.0, |entry| ((time - entry) / 0.8).clamp(0.0, 1.0));
            output[draw_count] = SpriteDrawC {
                sprite: particle.sprite,
                x,
                y,
                width,
                height,
                rotation_deg: rotation.to_degrees(),
                opacity: particle.opacity * entry_opacity,
                bright: particle.bright,
            };
            draw_count += 1;
        }
        draw_count
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn options() -> BackdropOptions {
        BackdropOptions {
            width: 200.0,
            height: 100.0,
            size: 2.3,
            speed: 0.1,
            speed_variation: 0.2,
            size_floor: 100.0 - 69.0 * 5.0 / 9.0,
            size_ceiling: 100.0 + 69.0 * 5.0 / 9.0,
            rotation_likelihood: 0.82,
            rotation_speed: 0.03,
            rotation_variation: 0.33,
            intensity_variation: 0.0,
            glow_likelihood: 0.11,
            scene_seed: 0,
        }
    }

    #[test]
    fn construction_uses_live_options_and_reuses_sprite_slots() {
        let a = WindowBackdropScene::new(options(), 12, 8);
        let b = WindowBackdropScene::new(options(), 12, 8);
        let other = WindowBackdropScene::new(BackdropOptions { scene_seed: 42, ..options() }, 12, 8);
        assert_ne!(a.particles[0].origin_x, other.particles[0].origin_x);
        assert_ne!(a.particles[0].phase, other.particles[0].phase);
        assert_eq!(a.particles.len(), 12);
        assert_eq!(a.particles[8].sprite, 0);
        assert_eq!(a.particles[0].origin_x, b.particles[0].origin_x);
        assert!(a.particles.iter().all(|p| (0.0..=1.0).contains(&p.opacity)));
        let zero_speed = WindowBackdropScene::new(
            BackdropOptions {
                speed: 0.0,
                ..options()
            },
            12,
            8,
        );
        assert!(
            zero_speed
                .particles
                .iter()
                .all(|p| p.speed == 0.0 && p.amplitude == 0.0 && p.spin == 0.0)
        );
    }

    #[test]
    fn artwork_departs_and_reenters_one_at_a_time_while_glyphs_wrap() {
        let mut scene = WindowBackdropScene::new(options(), 3, 3);
        let art = BackdropSprite {
            aspect_ratio: 1.4,
            artwork: true,
        };
        let glyph = BackdropSprite {
            aspect_ratio: 1.0,
            artwork: false,
        };
        let sprites = [art, art, glyph];
        let mut draws = [SpriteDrawC::default(); 3];
        for particle in &mut scene.particles {
            particle.origin_x = -200.0;
        }
        assert_eq!(scene.draw(0.0, false, &sprites, &mut draws), 3);
        assert!(!scene.particles.iter().any(|particle| particle.departed));
        assert_eq!(scene.draw(0.1, true, &sprites, &mut draws), 0);
        assert!(scene.particles[0].departed && scene.particles[1].departed);
        assert!(!scene.particles[2].departed);
        assert_eq!(scene.draw(0.2, true, &sprites, &mut draws), 2);
        assert_eq!((draws[0].sprite, draws[0].opacity, draws[1].sprite), (0, 0.0, 2));
        assert!(draws[0].x > 0.0 && draws[0].x < scene.width);
        assert!(draws[1].x > 0.0);
        assert_eq!(scene.draw(0.6, true, &sprites, &mut draws), 3);
        assert!((draws[0].opacity / scene.particles[0].opacity - 0.5).abs() < 1e-6);
        assert_eq!(draws[1].opacity, 0.0);
        assert_eq!(scene.draw(1.1, true, &sprites, &mut draws), 3);
        assert_eq!(draws[0].opacity, scene.particles[0].opacity);
    }
}
