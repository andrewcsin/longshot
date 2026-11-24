//! The generated traits of the services the first pass ported, wired as thin calls: `longshot/storage` (the `Store`
//! interface of each scope, `storage.save.slot`, `storage.save.flags`), `longshot/settings` and
//! `longshot/permissions`.

use std::sync::Arc;

use crate::bindings::{PermissionsApi, SettingsApi, StorageSaveApi, StorageSaveFlagsApi, StoreApi, StoreBinding};
use crate::call::{CallCx, Context, Promise};
use crate::error::{ApiError, ApiResult};
use crate::manifest::ModManifest;
use crate::storage::{Scope, Storage};
use crate::value::Json;

use super::Services;

fn scope_of(b: StoreBinding) -> Scope {
    match b {
        StoreBinding::StorageGlobal => Scope::Global,
        StoreBinding::StorageProfile => Scope::Profile,
        StoreBinding::StorageSave => Scope::Save,
    }
}

/// A stored value's JSON text as a value (`null` for none).
fn json_or_null(text: Option<Arc<str>>) -> ApiResult<Json> {
    match text {
        Some(t) => Json::parse(&t),
        None => Ok(Json::null()),
    }
}

impl Services {
    /// The calling mod's manifest: `ContextError` when it has none (a call from a mod the loader does not know).
    pub(crate) fn manifest_of(&self, cx: &CallCx<'_>) -> ApiResult<Arc<ModManifest>> {
        self.manifest(cx.mod_id.as_str()).ok_or_else(|| ApiError::context("the mod is not running"))
    }

    fn storage_mut(&self) -> std::cell::RefMut<'_, Storage> {
        self.storage.borrow_mut()
    }
}

impl StoreApi for Services {
    fn get(&self, cx: &mut CallCx<'_>, binding: StoreBinding, key: &str) -> ApiResult<Json> {
        let main = cx.main()?;
        let text = self.storage.borrow().get(main, cx.mod_id.as_str(), scope_of(binding), key)?;
        json_or_null(text)
    }

    fn has(&self, cx: &mut CallCx<'_>, binding: StoreBinding, key: &str) -> ApiResult<bool> {
        let main = cx.main()?;
        self.storage.borrow().has(main, cx.mod_id.as_str(), scope_of(binding), key)
    }

    fn set(&self, cx: &mut CallCx<'_>, binding: StoreBinding, key: &str, value: &Json) -> ApiResult<()> {
        let main = cx.main()?;
        self.storage_mut().set(main, cx.mod_id.as_str(), scope_of(binding), key, value.as_str())
    }

    fn remove(&self, cx: &mut CallCx<'_>, binding: StoreBinding, key: &str) -> ApiResult<()> {
        let main = cx.main()?;
        self.storage_mut().remove(main, cx.mod_id.as_str(), scope_of(binding), key)
    }

    fn keys(&self, cx: &mut CallCx<'_>, binding: StoreBinding) -> ApiResult<Vec<String>> {
        let main = cx.main()?;
        self.storage.borrow().keys(main, cx.mod_id.as_str(), scope_of(binding))
    }

    fn used_bytes(&self, cx: &mut CallCx<'_>, binding: StoreBinding) -> ApiResult<i64> {
        let main = cx.main()?;
        self.storage.borrow().used_bytes(main, cx.mod_id.as_str(), scope_of(binding))
    }

    fn data_version(&self, cx: &mut CallCx<'_>, binding: StoreBinding) -> ApiResult<i64> {
        let main = cx.main()?;
        self.storage.borrow().data_version(main, cx.mod_id.as_str(), scope_of(binding))
    }

    fn set_data_version(&self, cx: &mut CallCx<'_>, binding: StoreBinding, version: i64) -> ApiResult<()> {
        let main = cx.main()?;
        self.storage_mut().set_data_version(main, cx.mod_id.as_str(), scope_of(binding), version)
    }
}

impl StorageSaveApi for Services {
    fn slot(&self, cx: &mut CallCx<'_>) -> ApiResult<Option<i64>> {
        let main = cx.main()?;
        Ok(self.storage.borrow().slot(main).map(i64::from))
    }
}

impl StorageSaveFlagsApi for Services {
    fn get(&self, cx: &mut CallCx<'_>, name: &str) -> ApiResult<i64> {
        let main = cx.main()?;
        let m = self.manifest_of(cx)?;
        self.storage.borrow().flag_get(main, cx.mod_id.as_str(), &m, name)
    }

    fn has(&self, cx: &mut CallCx<'_>, name: &str) -> ApiResult<bool> {
        let m = self.manifest_of(cx)?;
        Ok(Storage::flag_has(&m, name))
    }

    fn set(&self, cx: &mut CallCx<'_>, name: &str, value: i64) -> ApiResult<()> {
        let main = cx.main()?;
        let m = self.manifest_of(cx)?;
        self.storage_mut().flag_set(main, cx.mod_id.as_str(), &m, name, value)
    }

    fn names(&self, cx: &mut CallCx<'_>) -> ApiResult<Vec<String>> {
        let m = self.manifest_of(cx)?;
        Ok(Storage::flag_names(&m))
    }
}

impl SettingsApi for Services {
    fn get(&self, cx: &mut CallCx<'_>, id: &str) -> ApiResult<Json> {
        let m = self.manifest_of(cx)?;
        let text = if cx.context == Context::Content {
            // (the content stage: before the game, no main thread; read only)
            self.settings.borrow().value(&self.storage.borrow(), cx.mod_id.as_str(), &m, id)?
        } else {
            let main = cx.main()?;
            self.settings.borrow().get(main, &self.storage.borrow(), cx.mod_id.as_str(), &m, id)?
        };
        Json::parse(&text)
    }

    fn set(&self, cx: &mut CallCx<'_>, id: &str, value: &Json) -> ApiResult<()> {
        let main = cx.main()?;
        let m = self.manifest_of(cx)?;
        let v = value.to_value()?;
        let mut storage = self.storage.borrow_mut();
        self.settings.borrow_mut().set(main, &mut storage, cx.mod_id.as_str(), &m, id, &v)
    }
}

impl PermissionsApi for Services {
    fn has(&self, cx: &mut CallCx<'_>, permission: &str) -> ApiResult<bool> {
        Ok(self.perms.borrow().has(cx.mod_id.as_str(), permission))
    }

    fn request(&self, cx: &mut CallCx<'_>, permission: &str, promise: Promise) -> ApiResult<()> {
        let main = cx.main()?;
        let m = self.manifest_of(cx)?;
        self.perms.borrow_mut().request(main, cx.mod_id.as_str(), &m, permission, promise)
    }
}
