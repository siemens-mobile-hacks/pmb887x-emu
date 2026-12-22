#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"

submodules=(hwdb bsp bts qemu)

for submodule in "${submodules[@]}"; do
	echo "Pushing $submodule..."
	git -C "$submodule" push
done

for submodule in "${submodules[@]}"; do
	commit=$(git rev-parse "HEAD:$submodule")
	git -C "$submodule" fetch --quiet
	if [[ -z $(git -C "$submodule" branch --remotes --contains "$commit") ]]; then
		echo "$submodule: commit $commit is not on the server, the parent repository is not pushed" >&2
		exit 1
	fi
done

echo "Pushing pmb887x-emu..."
git push
