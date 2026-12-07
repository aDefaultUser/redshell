//! Kept in its own test binary because it changes the process working directory.

use std::path::Path;

use redshell_ppc::manifest::{Manifest, STATICR_PAL_BASE};

#[test]
fn bare_file_name_manifests_resolve_against_the_working_directory() {
    let dir = std::env::temp_dir().join(format!("redshell-bare-manifest-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let json = Manifest::for_extracted_dir(Path::new("unused"), STATICR_PAL_BASE).to_json();
    std::fs::write(dir.join("manifest.json"), json).unwrap();
    std::env::set_current_dir(&dir).unwrap();

    let loaded = Manifest::load(Path::new("manifest.json")).unwrap();
    assert_eq!(loaded.root, Path::new("."));
    let absolute = loaded.absolutized();
    let cwd = std::env::current_dir().unwrap();
    assert_eq!(absolute.root, cwd);
    assert_eq!(absolute.dol.path, cwd.join("sys/main.dol"));
    assert_eq!(absolute.rels[0].path, cwd.join("files/rel/StaticR.rel"));

    std::env::set_current_dir(std::env::temp_dir()).unwrap();
    std::fs::remove_dir_all(&dir).unwrap();
}
