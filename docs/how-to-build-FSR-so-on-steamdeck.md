# 1. Create and enter Fedora Distrobox

```shell
distrobox create --name fedora-fsr4 --image registry.fedoraproject.org/fedora:latest
distrobox enter fedora-fsr4
```

# 2. Install dependencies

```shell
sudo dnf install -y git wget cmake gcc gcc-c++ make python3 python3-pip python3-zstandard llvm vulkan-loader-devel p7zip p7zip-plugins
```

# 3. Download and extract OptiScaler

```shell
wget -O /tmp/OptiScaler.7z \
  https://github.com/optiscaler/OptiScaler/releases/download/v0.9.4/Optiscaler_0.9.4-final.20260718._MM.7z

mkdir -p /tmp/optiscaler
7z x /tmp/OptiScaler.7z -o/tmp/optiscaler
```

# 4. Locate AMD DLL

```shell
DLL="$(find /tmp/optiscaler -iname 'amd_fidelityfx_upscaler_dx12.dll' -print -quit)"
test -n "$DLL" || { echo "AMD DLL not found"; exit 1; }
```

# 5. Clone FSR4-VK

```shell
cd ~
git clone https://github.com/Astyyyyy/fsr4-vk.git
cd fsr4-vk
git submodule update --init --recursive
```

# 6. Generate FSR4 assets

```shell
python3 tools/setup.py --dll "$DLL" || exit 1
```

# 7. Build Vulkan library

```shell
bash tools/build/linux.sh || exit 1
```

# 8. Copy result to SteamOS home directory

```shell
cp build/linux/amd_fidelityfx_upscaler_vk.so ~/amd_fidelityfx_upscaler_vk.so

echo "BUILD SUCCESSFUL: ~/amd_fidelityfx_upscaler_vk.so"
```

# 9. Cleanup (Optional)

```shell
# Remove Fedora Distrobox container
distrobox rm --force fedora-fsr4

# Remove source code and build files
rm -rf ~/fsr4-vk

echo "FSR4 build environment removed."
```