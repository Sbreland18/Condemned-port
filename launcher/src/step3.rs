//! Step 3's wiring: the build on a worker thread with step and overall progress, the log
//! tail, cancel, and Launch. The steps themselves are in pipeline.rs.

use crate::evidence::{self, Candidate};
use crate::pipeline::{self, Paths, Report, StepState};
use crate::setup;
use crate::{AppWindow, BuildStep};
use slint::{ComponentHandle, Model, ModelRc, SharedString, VecModel, Weak};
use std::path::{Path, PathBuf};
use std::process::Child;
use std::rc::Rc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

/// The source tree: launcher.ini `Source`, else the checkout this launcher was built from.
pub fn source_tree(root: &Path) -> PathBuf {
    setup::read_setting(root, "Source")
        .map(PathBuf::from)
        .unwrap_or_else(|| plain_path(PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("..").canonicalize().unwrap_or_default()))
}

/// canonicalize() gives `\\?\C:\...` paths, which compilers' include searches do not take.
fn plain_path(p: PathBuf) -> PathBuf {
    match p.to_str().and_then(|s| s.strip_prefix(r"\\?\")) {
        Some(rest) if !rest.starts_with("UNC") => PathBuf::from(rest),
        _ => p,
    }
}

pub fn paths(root: &Path) -> Paths {
    let profile = setup::active_profile(root);
    Paths { source: source_tree(root), work: root.join("builds").join("current"), profile: setup::profile_dir(root, &profile), logs: root.join("logs") }
}

/// The verified copy remembered in launcher.ini (step 2 writes it).
pub fn remembered_copy(root: &Path) -> Option<Candidate> {
    let path = setup::read_setting(root, "Evidence")?;
    evidence::classify(Path::new(&path))
}

struct UiReport {
    weak: Weak<AppWindow>,
    last_progress: std::time::Instant,
}

impl Report for UiReport {
    fn step(&mut self, index: usize, state: StepState, note: &str) {
        let (weak, note) = (self.weak.clone(), SharedString::from(note));
        let _ = slint::invoke_from_event_loop(move || {
            let Some(app) = weak.upgrade() else { return };
            let steps = app.get_build_steps();
            if let Some(mut s) = steps.row_data(index) {
                s.state = match state {
                    StepState::Running => 1,
                    StepState::Done => 2,
                    StepState::Skipped => 3,
                    StepState::Failed => 4,
                };
                s.note = note;
                if matches!(state, StepState::Done | StepState::Skipped) {
                    s.progress = 1.0;
                }
                steps.set_row_data(index, s);
            }
            if matches!(state, StepState::Done | StepState::Skipped) {
                app.set_build_progress(pipeline::overall(index, 1.0));
            }
        });
    }

    fn progress(&mut self, index: usize, fraction: f32) {
        if self.last_progress.elapsed().as_millis() < 100 && fraction < 1.0 {
            return;
        }
        self.last_progress = std::time::Instant::now();
        let weak = self.weak.clone();
        let _ = slint::invoke_from_event_loop(move || {
            let Some(app) = weak.upgrade() else { return };
            let steps = app.get_build_steps();
            if let Some(mut s) = steps.row_data(index) {
                s.progress = fraction;
                steps.set_row_data(index, s);
            }
            app.set_build_progress(pipeline::overall(index, fraction));
        });
    }

    fn line(&mut self, text: &str) {
        let (weak, text) = (self.weak.clone(), SharedString::from(text.chars().take(240).collect::<String>()));
        let _ = slint::invoke_from_event_loop(move || {
            let Some(app) = weak.upgrade() else { return };
            let model = app.get_build_log();
            if let Some(vec) = model.as_any().downcast_ref::<VecModel<SharedString>>() {
                vec.push(text);
                while vec.row_count() > 14 {
                    vec.remove(0);
                }
            }
        });
    }
}

fn reset_steps(app: &AppWindow, built: bool) {
    let steps: Vec<BuildStep> = pipeline::STEPS
        .iter()
        .map(|name| BuildStep { name: (*name).into(), state: if built { 2 } else { 0 }, progress: if built { 1.0 } else { 0.0 }, note: "".into() })
        .collect();
    app.set_build_steps(ModelRc::new(VecModel::from(steps)));
    app.set_build_log(ModelRc::new(VecModel::<SharedString>::default()));
    app.set_build_progress(if built { 1.0 } else { 0.0 });
}

pub fn refresh(app: &AppWindow, root: &Path) {
    let p = paths(root);
    let copy = remembered_copy(root);
    app.set_build_source(p.source.display().to_string().into());
    app.set_build_copy(copy.as_ref().map(|c| format!("{} ({})", c.path.display(), c.kind.name())).unwrap_or_default().into());
    app.set_can_launch(p.built());
    if !app.get_building() {
        reset_steps(app, p.built());
        app.set_build_status(
            if p.built() {
                "Built. Launch starts the game with the selected profile.".into()
            } else if copy.is_none() {
                "Check your copy in step 2 first.".into()
            } else {
                "Ready to reconstruct: a few minutes on a fast PC, longer on fewer cores; mostly compiling.".into()
            }
        );
    }
}

pub fn install(app: &AppWindow, root: PathBuf) {
    let root = Rc::new(root);
    let cancel = Arc::new(AtomicBool::new(false));
    let child: Arc<Mutex<Option<Child>>> = Arc::default();
    refresh(app, &root);

    let (weak, r, c, ch) = (app.as_weak(), root.clone(), cancel.clone(), child.clone());
    app.on_start_build(move || {
        let Some(app) = weak.upgrade() else { return };
        let Some(copy) = remembered_copy(&r) else {
            app.set_build_status("Check your copy in step 2 first.".into());
            return;
        };
        reset_steps(&app, false);
        app.set_building(true);
        app.set_can_launch(false);
        app.set_build_status("Reconstructing...".into());
        c.store(false, Ordering::Relaxed);
        let paths = paths(&r);
        let (weak, cancel, child) = (app.as_weak(), c.clone(), ch.clone());
        std::thread::spawn(move || {
            let mut report = UiReport { weak: weak.clone(), last_progress: std::time::Instant::now() };
            let result = pipeline::build(&paths, &copy, &mut report, cancel, child);
            let built = paths.built();
            let _ = slint::invoke_from_event_loop(move || {
                let Some(app) = weak.upgrade() else { return };
                app.set_building(false);
                app.set_can_launch(built);
                app.set_build_status(match result {
                    Ok(log) => format!("Built. Log: {}", log.display()).into(),
                    Err((step, why)) => format!("{} failed: {why}", pipeline::STEPS[step]).into(),
                });
            });
        });
    });

    let (c, ch) = (cancel.clone(), child.clone());
    app.on_cancel_build(move || {
        c.store(true, Ordering::Relaxed);
        if let Some(child) = ch.lock().unwrap().as_mut() {
            let _ = child.kill();
        }
    });

    let (weak, r) = (app.as_weak(), root.clone());
    app.on_launch_game(move || {
        let Some(app) = weak.upgrade() else { return };
        let p = paths(&r);
        let profile = setup::active_profile(&r);
        let args = setup::game_args(&r, &profile);
        let active_mods = setup::profile_dir(&r, &profile).join("active-mods");
        match pipeline::launch(&p, &args, &active_mods) {
            Ok(_) => app.set_build_status(format!("Started with profile \"{profile}\".").into()),
            Err(e) => app.set_build_status(format!("Could not start the game: {e}").into()),
        }
    });

    let weak = app.as_weak();
    app.on_refresh_build(move || {
        if let Some(app) = weak.upgrade() {
            refresh(&app, &root);
        }
    });
}

/// `--build-headless`: the same build with no window, for tests. Progress goes to the log.
pub fn headless(root: &Path, copy_path: &Path) -> i32 {
    struct Quiet;
    impl Report for Quiet {
        fn step(&mut self, _: usize, _: StepState, _: &str) {}
        fn progress(&mut self, _: usize, _: f32) {}
        fn line(&mut self, _: &str) {}
    }
    let Some(copy) = evidence::classify(copy_path) else { return 2 };
    let paths = paths(root);
    match pipeline::build(&paths, &copy, &mut Quiet, Arc::default(), Arc::default()) {
        Ok(_) => 0,
        Err((step, why)) => {
            let _ = std::fs::write(root.join("logs").join("headless-failure.txt"), format!("{}: {why}\n", pipeline::STEPS[step]));
            1
        }
    }
}
