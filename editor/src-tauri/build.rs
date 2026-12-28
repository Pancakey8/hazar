use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

fn collect_files(root: &Path, directory: &Path, files: &mut Vec<PathBuf>) {
    let Ok(entries) = fs::read_dir(directory) else {
        return;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_dir() {
            collect_files(root, &path, files);
        } else if path.is_file() {
            let relative = path.strip_prefix(root).unwrap_or(&path);
            files.push(relative.to_path_buf());
        }
    }
}

fn rerun_cpp(root: &Path) {
    println!(
        "cargo:rerun-if-changed={}",
        root.join("CMakeLists.txt").display()
    );
    let mut files = Vec::new();
    collect_files(root, &root.join("include").join("hazar"), &mut files);
    collect_files(root, &root.join("src"), &mut files);
    for file in files {
        println!("cargo:rerun-if-changed={}", root.join(file).display());
    }
}

fn build_core(root: &Path) -> PathBuf {
    let out_dir = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR is set"));
    let build_dir = out_dir.join("cmake-build");
    let lib_dir = out_dir.join("cmake-lib");
    let profile = env::var("PROFILE").unwrap_or_else(|_| "debug".to_string());
    let build_type = if profile == "release" {
        "Release"
    } else {
        "Debug"
    };
    let generator = if Command::new("ninja").arg("--version").output().is_ok() {
        Some("Ninja")
    } else {
        None
    };

    let mut configure = Command::new("cmake");
    configure
        .arg("-S")
        .arg(root)
        .arg("-B")
        .arg(&build_dir)
        .arg(format!("-DCMAKE_BUILD_TYPE={build_type}"))
        .arg("-DCMAKE_POSITION_INDEPENDENT_CODE=ON")
        .arg(format!(
            "-DCMAKE_ARCHIVE_OUTPUT_DIRECTORY={}",
            lib_dir.display()
        ));
    if let Some(name) = generator {
        configure.arg("-G").arg(name);
    }
    let status = configure
        .status()
        .expect("failed to launch cmake configure for hazar");
    assert!(status.success(), "cmake configure failed for hazar");

    let status = Command::new("cmake")
        .arg("--build")
        .arg(&build_dir)
        .arg("--target")
        .arg("hazar")
        .arg("--config")
        .arg(build_type)
        .status()
        .expect("failed to launch cmake build for hazar");
    assert!(status.success(), "cmake build failed for hazar");
    lib_dir
}

fn link_icu() {
    let output = Command::new("pkg-config")
        .args(["--libs", "icu-uc"])
        .output();
    if let Ok(output) = output {
        if output.status.success() {
            let text = String::from_utf8_lossy(&output.stdout);
            for token in text.split_whitespace() {
                if let Some(lib) = token.strip_prefix("-l") {
                    println!("cargo:rustc-link-lib=dylib={lib}");
                } else if let Some(path) = token.strip_prefix("-L") {
                    println!("cargo:rustc-link-search=native={path}");
                }
            }
            return;
        }
    }
    println!("cargo:rustc-link-lib=dylib=icuuc");
}

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("manifest dir"));
    let root = manifest_dir
        .parent()
        .and_then(Path::parent)
        .expect("repository root");
    tauri_build::build();
    rerun_cpp(root);
    for file in ["src/bridge.rs", "src/bridge.hpp", "src/bridge.cpp"] {
        println!(
            "cargo:rerun-if-changed={}",
            manifest_dir.join(file).display()
        );
    }

    let lib_dir = build_core(root);
    link_icu();
    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    println!("cargo:rustc-link-lib=static=hazar");
    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    match target_os.as_str() {
        "macos" | "ios" | "tvos" | "watchos" | "visionos" => {
            println!("cargo:rustc-link-lib=dylib=c++");
        }
        "windows" => {}
        _ => {
            println!("cargo:rustc-link-lib=dylib=stdc++");
        }
    }

    let mut bridge = cxx_build::bridge("src/bridge.rs");
    bridge
        .file("src/bridge.cpp")
        .include("src")
        .include(root.join("include"))
        .std("c++23")
        .flag_if_supported("-Wall")
        .flag_if_supported("-Wextra")
        .flag_if_supported("-Wpedantic")
        .flag_if_supported("-Werror")
        .compile("hazar-bridge");
}
