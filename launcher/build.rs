// Compiles the interface (ui/app.slint) into Rust at build time.
fn main() {
    slint_build::compile("ui/app.slint").expect("ui/app.slint did not compile");
}
