//! The Condemned launcher, local builder and installer (CLAUDE.md §5.6; docs/phase7-launcher.md).
//!
//! Command line (for tests and screenshots):
//!   --step N          open on intake step N (1-3)
//!   --about           open with the About screen showing
//!   --high-contrast   start in High Contrast
//!   --verify-path P   pick the copy at P in step 2 and check it at start
//!   --snapshot FILE   write the window to FILE (.bmp) after a moment, then quit
//!   --snapshot-after MS   how long that moment is (1500 ms)
//!   --local-appdata DIR   use DIR in place of %LOCALAPPDATA% (tests: scratch install folders)
//!   --shortcut-dir DIR    make shortcuts in DIR in place of the Start Menu and Desktop (repeatable)
//!   --no-relaunch     after Install, stay in this copy instead of starting the installed one
//!   --choose install|portable|later   press that choice at start (tests)
//!   --start-build MS  press Reconstruct MS milliseconds after start (tests)
//!   --steam-vdf FILE  Add to Steam writes FILE in place of Steam's own lists (tests)
//!   --launch          start the game with the active profile and exit (the Steam shortcut)
//!   --uninstall MS [--remove-profiles]  press Uninstall twice MS milliseconds after start (tests)
//!   --check-updates MS  press Check (updates) MS milliseconds after start (tests)
//!   --build-headless COPY   build from COPY with no window into the data folder, then exit
//!                     (0 built, 1 a step failed: logs\headless-failure.txt, 2 not a copy)

#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod diag;
mod evidence;
mod manifest;
mod setup;
mod setup_ui;
mod pipeline;
mod step3;
mod logs;
mod mods;
mod modules;
mod steam;
mod tools_ui;
mod updates;
mod sounds;
mod step2;

use slint::{ComponentHandle, Image, ModelRc, Rgba8Pixel, SharedPixelBuffer, Timer, TimerMode, VecModel};
use std::{cell::Cell, rc::Rc, time::Duration};

slint::include_modules!();

fn apply_diagnostic(app: &AppWindow) {
    let report = diag::run();
    let rows: Vec<DiagRow> = report
        .rows
        .into_iter()
        .map(|r| DiagRow { label: r.label.into(), value: r.value.into(), level: r.level })
        .collect();
    app.set_diag_rows(ModelRc::new(VecModel::from(rows)));
    app.set_tier_title(report.tier_title.into());
    app.set_tier_body(report.tier_body.into());
    app.set_tier_level(report.tier_level);
}

/// A 256x256 tile of grey noise for the film grain (a fixed seed: the same every run).
fn grain_tile() -> Image {
    let mut buffer = SharedPixelBuffer::<Rgba8Pixel>::new(256, 256);
    let mut seed: u32 = 0x2545_F491;
    for px in buffer.make_mut_slice() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        let v = (seed >> 24) as u8;
        *px = Rgba8Pixel { r: v, g: v, b: v, a: 255 };
    }
    Image::from_rgba8(buffer)
}

/// Writes a snapshot as a 32-bit BMP (no image crate needed).
fn write_bmp(path: &str, width: u32, height: u32, rgba: &[u8]) -> std::io::Result<()> {
    let size = 54 + rgba.len() as u32;
    let mut out = Vec::with_capacity(size as usize);
    out.extend_from_slice(b"BM");
    out.extend_from_slice(&size.to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes());
    out.extend_from_slice(&54u32.to_le_bytes());
    out.extend_from_slice(&40u32.to_le_bytes());
    out.extend_from_slice(&(width as i32).to_le_bytes());
    out.extend_from_slice(&(-(height as i32)).to_le_bytes()); // top-down
    out.extend_from_slice(&1u16.to_le_bytes());
    out.extend_from_slice(&32u16.to_le_bytes());
    out.extend_from_slice(&[0u8; 24]);
    for px in rgba.chunks_exact(4) {
        out.extend_from_slice(&[px[2], px[1], px[0], 255]);
    }
    std::fs::write(path, out)
}

/// %LOCALAPPDATA% on Windows; elsewhere $XDG_DATA_HOME, else ~/.local/share.
fn local_app_data(given: Option<String>) -> std::path::PathBuf {
    if let Some(dir) = given {
        return dir.into();
    }
    if cfg!(windows) {
        return std::env::var_os("LOCALAPPDATA").map(Into::into).unwrap_or_default();
    }
    std::env::var_os("XDG_DATA_HOME")
        .map(std::path::PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| std::path::PathBuf::from(h).join(".local").join("share")))
        .unwrap_or_default()
}

fn main() -> Result<(), slint::PlatformError> {
    let args: Vec<String> = std::env::args().collect();
    let arg_value = |name: &str| args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).cloned();

    if args.iter().any(|a| a == "--launch") {
        let local_app_data = local_app_data(arg_value("--local-appdata"));
        let exe_dir = std::env::current_exe().ok().and_then(|e| e.parent().map(|p| p.to_path_buf())).unwrap_or_default();
        let layout = setup::detect(&exe_dir, &local_app_data);
        if step3::launch(&layout.root).is_ok() {
            return Ok(());
        }
        // Nothing built yet: open the launcher instead.
    }
    if let Some(copy) = arg_value("--build-headless") {
        let local_app_data = local_app_data(arg_value("--local-appdata"));
        let exe_dir = std::env::current_exe().ok().and_then(|e| e.parent().map(|p| p.to_path_buf())).unwrap_or_default();
        let layout = setup::detect(&exe_dir, &local_app_data);
        let _ = setup::prepare(&layout);
        std::process::exit(step3::headless(&layout.root, std::path::Path::new(&copy)));
    }
    let app = AppWindow::new()?;
    app.set_version(concat!("v", env!("CARGO_PKG_VERSION")).into());
    app.set_grain(grain_tile());
    apply_diagnostic(&app);
    if let Some(step) = arg_value("--step").and_then(|s| s.parse::<i32>().ok()) {
        app.set_step((step - 1).clamp(0, 3));
    }
    app.set_about_open(args.iter().any(|a| a == "--about"));
    app.global::<Theme>().set_high_contrast(args.iter().any(|a| a == "--high-contrast"));

    let local_app_data = local_app_data(arg_value("--local-appdata"));
    let exe_dir = std::env::current_exe().ok().and_then(|e| e.parent().map(|p| p.to_path_buf())).unwrap_or_default();
    let mut shortcut_dirs: Vec<std::path::PathBuf> =
        args.windows(2).filter(|w| w[0] == "--shortcut-dir").map(|w| w[1].clone().into()).collect();
    if shortcut_dirs.is_empty() {
        shortcut_dirs = setup::shortcut_dirs();
    }
    let layout = setup_ui::install(
        &app,
        setup::detect(&exe_dir, &local_app_data),
        setup_ui::Options { shortcut_dirs: shortcut_dirs.clone(), relaunch: !args.iter().any(|a| a == "--no-relaunch") },
    );
    match arg_value("--choose").as_deref() {
        Some("install") => app.invoke_do_install(),
        Some("portable") => app.invoke_do_portable(),
        Some("later") => app.invoke_setup_later(),
        _ => {}
    }
    step3::install(&app, layout.root.clone());
    tools_ui::install(
        &app,
        layout.root.clone(),
        tools_ui::Options {
            steam_vdf: arg_value("--steam-vdf").map(Into::into),
            layout: (*layout).clone(),
            shortcut_dirs,
        },
    );
    // UI sounds: on unless launcher.ini says UiSounds = off.
    let sounds_on = setup::read_setting(&layout.root, "UiSounds").is_none_or(|v| !v.eq_ignore_ascii_case("off"));
    sounds::set_enabled(sounds_on);
    app.set_ui_sounds(sounds_on);
    let root = layout.root.clone();
    app.on_ui_sounds_changed(move |on| {
        sounds::set_enabled(on);
        let _ = setup::write_setting(&root, "UiSounds", if on { "on" } else { "off" });
        if on {
            sounds::play(sounds::Sound::Click);
        }
    });
    app.on_play_sound(|which| sounds::play(if which == 1 { sounds::Sound::Page } else { sounds::Sound::Click }));
    let step2 = step2::install(&app, layout.root.clone());
    if let Some(path) = arg_value("--verify-path") {
        step2::pick(&app, &step2, path.into());
    }

    let weak = app.as_weak();
    app.on_refresh_diagnostic(move || {
        if let Some(app) = weak.upgrade() {
            apply_diagnostic(&app);
        }
    });

    // Film grain: the tile jumps to a new offset 12 times a second (still with Reduced Motion).
    let grain_timer = Timer::default();
    let weak = app.as_weak();
    let frame = Cell::new(0u32);
    grain_timer.start(TimerMode::Repeated, Duration::from_millis(83), move || {
        if let Some(app) = weak.upgrade() {
            let n = frame.get().wrapping_mul(2_654_435_761).wrapping_add(1);
            frame.set(n);
            app.set_grain_x(((n >> 8) % 256) as f32);
            app.set_grain_y(((n >> 16) % 256) as f32);
        }
    });

    // Controllers (XInput): D-pad left/right pick a step, Y the About screen, B back, X re-check.
    let pad_timer = Timer::default();
    let weak = app.as_weak();
    let last = Rc::new(Cell::new(0u16));
    pad_timer.start(TimerMode::Repeated, Duration::from_millis(50), move || {
        let Some(app) = weak.upgrade() else { return };
        let pads = diag::controllers();
        app.set_controller(match pads.len() {
            0 => "no controller".into(),
            1 => format!("controller {} connected", pads[0].slot + 1).into(),
            n => format!("{n} controllers connected").into(),
        });
        let buttons = pads.iter().fold(0u16, |b, p| b | p.buttons);
        let pressed = buttons & !last.get();
        last.set(buttons);
        if pressed & 0xF000 != 0 {
            sounds::play(sounds::Sound::Click);
        }
        if pressed & 0x0008 != 0 {
            app.invoke_next_step();
        }
        if pressed & 0x0004 != 0 {
            app.invoke_previous_step();
        }
        if pressed & 0x8000 != 0 {
            app.set_about_open(!app.get_about_open());
        }
        if pressed & 0x2000 != 0 {
            app.invoke_back();
        }
        if pressed & 0x4000 != 0 {
            apply_diagnostic(&app);
        }
    });

    let build_timer = Timer::default();
    if let Some(ms) = arg_value("--start-build").and_then(|v| v.parse::<u64>().ok()) {
        let weak = app.as_weak();
        build_timer.start(TimerMode::SingleShot, Duration::from_millis(ms), move || {
            if let Some(app) = weak.upgrade() {
                app.invoke_start_build();
            }
        });
    }

    let uninstall_timer = Timer::default();
    if let Some(ms) = arg_value("--uninstall").and_then(|v| v.parse::<u64>().ok()) {
        let weak = app.as_weak();
        let keep = !args.iter().any(|a| a == "--remove-profiles");
        uninstall_timer.start(TimerMode::SingleShot, Duration::from_millis(ms), move || {
            if let Some(app) = weak.upgrade() {
                app.set_keep_profiles(keep);
                app.invoke_uninstall();
            }
        });
    }

    let check_timer = Timer::default();
    if let Some(ms) = arg_value("--check-updates").and_then(|v| v.parse::<u64>().ok()) {
        let weak = app.as_weak();
        check_timer.start(TimerMode::SingleShot, Duration::from_millis(ms), move || {
            if let Some(app) = weak.upgrade() {
                app.invoke_check_updates();
            }
        });
    }

    let snapshot_timer = Timer::default();
    if let Some(path) = arg_value("--snapshot") {
        let weak = app.as_weak();
        snapshot_timer.start(TimerMode::SingleShot, Duration::from_millis(arg_value("--snapshot-after").and_then(|v| v.parse().ok()).unwrap_or(1500)), move || {
            if let Some(app) = weak.upgrade() {
                match app.window().take_snapshot() {
                    Ok(shot) => {
                        if let Err(e) = write_bmp(&path, shot.width(), shot.height(), shot.as_bytes()) {
                            eprintln!("snapshot: {e}");
                        }
                    }
                    Err(e) => eprintln!("snapshot: {e}"),
                }
                let _ = slint::quit_event_loop();
            }
        });
    }

    app.run()
}
