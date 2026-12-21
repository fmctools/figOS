// Builds figOS with its Watch Pro 2 board layer (boards/wp2) into libfigos.a with arm-none-eabi-gcc and links it with newlib.
use std::{collections::HashMap, env, path::{Path, PathBuf}, process::Command};

// where ../build puts target/figos-fonts.bin (pack.py FONTS_AT): NOR after app.bin and
// its stub, read in place; the NOR app partition ends at 0x1034B000
const FONTS_AT: u32 = 0x1027_0000;
const BOARD: &str = "../..";
const FONTS_MAX: usize = 0x1034_B000 - FONTS_AT as usize;

fn gcc_lib_dir(arch: &[&str], lib: &str) -> PathBuf {
    let out = Command::new("arm-none-eabi-gcc").args(arch).arg(format!("-print-file-name={lib}")).output()
        .expect("arm-none-eabi-gcc (nix-shell -p gcc-arm-embedded)");
    PathBuf::from(String::from_utf8(out.stdout).unwrap().trim()).parent().unwrap().to_path_buf()
}

fn main() {
    let here = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").unwrap());
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let ok = Command::new("make").arg("-C").arg(here.join(BOARD)).arg(format!("OUT={}", out.display()))
        .arg("-j8").status().expect("make").success();
    assert!(ok, "boards/wp2 failed to build");
    // the same multilib the C was built for (boards/wp2/Makefile ARCH)
    let arch = ["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=softfp", "-mfpu=fpv5-sp-d16"];
    println!("cargo:rustc-link-search={}", out.display());
    println!("cargo:rustc-link-search={}", gcc_lib_dir(&arch, "libc.a").display());
    println!("cargo:rustc-link-search={}", gcc_lib_dir(&arch, "libgcc.a").display());
    println!("cargo:rustc-link-search={}", here.display());
    // as link-lib, not link-arg: rustc puts these before compiler_builtins, whose libm (sqrtf, powf, …) is built
    // with movw/movt that the loader cannot relocate; newlib's wins (lld takes the first archive that defines a symbol)
    for l in ["figos", "m", "c", "gcc"] {
        println!("cargo:rustc-link-lib=static={l}");
    }
    // full newlib, not nano: nano's memset/memcpy go a byte at a time (figOS clears 567 KB of frame a frame: 18 ms in the
    // emulator), and its printf drops %f, which shifts a later %s (figOS formats floats)
    // the heap's ledger (boards/wp2 syscalls.c): every malloc, calloc, realloc and free through its wrapper
    for f in ["malloc", "calloc", "realloc", "free"] {
        println!("cargo:rustc-link-arg=--wrap={f}");
    }
    fonts(&here, &out);
    println!("cargo:rerun-if-env-changed=FIGOS_LOG");
    println!("cargo:rerun-if-changed=figos.ld");
    for d in ["../..", "../../../../components", "../../../../apps"] { println!("cargo:rerun-if-changed={d}"); }
}

// Packs boards/wp2/Makefile's fonts.txt into target/figos-fonts.bin: "figOSfnt", u32 size, u32 FNV-1a of the fonts, then
// each kept font 4-aligned. Links each font's _binary_<file>_start to its NOR address, a dropped one to its alias's.
// The image checks the header (src/main.rs), so a firmware with other fonts refuses this image instead of crashing.
fn fonts(here: &Path, out: &Path) {
    let list = std::fs::read_to_string(out.join("fonts.txt")).unwrap();
    let stem = |p: &str| Path::new(p).file_stem().unwrap().to_str().unwrap().to_string();
    let aliases: HashMap<String, String> = list.lines().filter_map(|l| l.strip_prefix("alias "))
        .map(|l| { let (a, b) = l.split_once(' ').unwrap(); (a.to_string(), b.to_string()) }).collect();
    let files: Vec<&str> = list.lines().filter(|l| !l.starts_with("alias ")).collect();
    let mut blob = vec![0u8; 16];
    let mut at = HashMap::new();
    for f in files.iter().filter(|f| !aliases.contains_key(&stem(f))) {
        at.insert(stem(f), FONTS_AT + blob.len() as u32);
        blob.extend(std::fs::read(f).unwrap());
        blob.resize(blob.len().next_multiple_of(4), 0);
    }
    assert!(blob.len() <= FONTS_MAX, "fonts take {} bytes, NOR holds {FONTS_MAX}: alias more (boards/wp2/Makefile)", blob.len());
    let hash = blob[16..].iter().fold(0x811C_9DC5u32, |h, &b| (h ^ b as u32).wrapping_mul(0x0100_0193));
    blob[..8].copy_from_slice(b"figOSfnt");
    let size = blob.len() as u32;
    blob[8..12].copy_from_slice(&size.to_le_bytes());
    blob[12..16].copy_from_slice(&hash.to_le_bytes());
    for f in &files {
        let name = Path::new(f).file_name().unwrap().to_str().unwrap().replace(['-', '.'], "_");
        let s = stem(f);
        let addr = at[aliases.get(&s).unwrap_or(&s)];
        println!("cargo:rustc-link-arg=--defsym=_binary_{name}_start={addr:#x}");
    }
    println!("cargo:rustc-env=FIGOS_FONTS_AT={FONTS_AT}");
    println!("cargo:rustc-env=FIGOS_FONTS_HASH={hash}");
    // ponytail: written outside OUT_DIR, where ../build expects it
    let target = here.join("../target");
    std::fs::create_dir_all(&target).unwrap();
    std::fs::write(target.join("figos-fonts.bin"), &blob).unwrap();
}
