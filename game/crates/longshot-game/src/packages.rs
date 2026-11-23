//! The loader's packages (`api::loader::Packages`) over the content layer's archive reader (`content::archive`): a
//! mod in one file (`.lsmod`, or a `.zip` with `mod.json` at its root), checked whole when it is opened.

use std::path::{Path, PathBuf};

use api::loader::{Package, Packages};
use content::archive::Archive;

/// The archive reader, as the loader opens packages with it.
#[derive(Debug, Default, Clone, Copy)]
pub struct ArchivePackages;

/// One package, open.
struct ArchivePackage(Archive);

impl Package for ArchivePackage {
    fn has_manifest(&self) -> bool {
        self.0.has_manifest()
    }

    fn read(&self, name: &str, limit: usize) -> Result<Vec<u8>, String> {
        let i = self.0.find(name).ok_or_else(|| format!("{name} is not in the package"))?;
        self.0.read(i, limit).map_err(|e| e.to_string())
    }

    fn names(&self) -> Vec<String> {
        (0..self.0.count())
            .filter(|&i| !self.0.is_folder(i))
            .filter_map(|i| self.0.name(i).map(str::to_owned))
            .collect()
    }

    fn unpack(&self, cache: &Path) -> Result<PathBuf, String> {
        self.0.unpack(cache).map_err(|e| e.to_string())
    }
}

impl Packages for ArchivePackages {
    fn open(&self, path: &Path) -> Result<Box<dyn Package>, String> {
        Archive::open(path, None).map(|a| Box::new(ArchivePackage(a)) as Box<dyn Package>).map_err(|e| e.to_string())
    }
}
