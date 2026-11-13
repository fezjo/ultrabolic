use std::path::Path;

fn main() {
    println!("cargo:rerun-if-changed=src/shim.c");
    println!("cargo:rustc-check-cfg=cfg(has_ghostty_vt)");

    let include = ["/usr/include", "/usr/local/include"]
        .iter()
        .map(Path::new)
        .find(|path| path.join("ghostty/vt.h").exists());
    let libdir = ["/usr/lib", "/usr/lib64", "/usr/local/lib"]
        .iter()
        .map(Path::new)
        .find(|path| path.join("libghostty-vt.so").exists());

    let (Some(include), Some(libdir)) = (include, libdir) else {
        return;
    };

    cc::Build::new()
        .file("src/shim.c")
        .include(include)
        .warnings(false)
        .compile("uvt_shim");

    println!("cargo:rustc-link-search=native={}", libdir.display());
    println!("cargo:rustc-link-lib=dylib=ghostty-vt");
    println!("cargo:rustc-cfg=has_ghostty_vt");
}
