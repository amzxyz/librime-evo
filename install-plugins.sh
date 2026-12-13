#!/usr/bin/env bash

set -euo pipefail

cd "$(dirname "$0")"

clone_options=(
    --config 'remote.origin.fetch=+refs/pull/*:refs/remotes/origin/*'
    --depth 1
    --no-single-branch
)

source_tmp=""
cleanup_source() {
    if [[ -n "$source_tmp" ]]; then
        rm -rf -- "$source_tmp"
    fi
}
trap cleanup_source EXIT

if [[ "${1:-}" =~ ^run=(.*)$ ]]; then
    custom_install="${BASH_REMATCH[1]}"
    shift
fi

install_collection_package() {
    local slug="$1"
    local ref_name="$2"
    local owner remainder repository subdir project plugin_dir marker
    owner="${slug%%/*}"
    remainder="${slug#*/}"
    repository="${remainder%%/*}"
    subdir="${remainder#*/}"

    if [[ "$owner" == "$slug" || "$repository" == "$remainder" ||
          -z "$owner" || -z "$repository" || -z "$subdir" ||
          "$subdir" == /* || "$subdir" == */ ]]; then
        echo "Invalid collection plugin reference: $slug (expected owner/repository/subdirectory)" >&2
        return 1
    fi
    case "/$subdir/" in
        *"/../"*|*"/./"*)
            echo "Unsafe collection subdirectory: $subdir" >&2
            return 1
            ;;
    esac

    project="${subdir##*/}"
    if [[ ! "$project" =~ ^[A-Za-z0-9._-]+$ ]]; then
        echo "Invalid plugin directory name: $project" >&2
        return 1
    fi
    plugin_dir="plugins/$project"
    marker="$plugin_dir/.rime-plugin-source"

    # A developer's existing local plugin directory takes precedence. CI starts
    # with a clean checkout, so it stages the requested remote source here.
    if [[ -d "$plugin_dir" && ! -f "$marker" ]]; then
        if [[ -f "$plugin_dir/CMakeLists.txt" ]]; then
            echo "Using local plugin source: $plugin_dir"
            return 0
        fi
        echo "Refusing to overwrite existing directory: $plugin_dir" >&2
        return 1
    fi

    if [[ -f "$marker" ]]; then
        local existing_repository existing_path
        existing_repository="$(sed -n 's/^repository=//p' "$marker" | head -n 1)"
        existing_path="$(sed -n 's/^path=//p' "$marker" | head -n 1)"
        if [[ "$existing_repository" != "$owner/$repository" || "$existing_path" != "$subdir" ]]; then
            echo "$plugin_dir is staged from a different source; refusing to replace it." >&2
            return 1
        fi
        rm -rf -- "$plugin_dir"
    fi

    source_tmp="$(mktemp -d "${TMPDIR:-/tmp}/rime-plugin.XXXXXX")"
    echo "Fetching $owner/$repository:$subdir${ref_name:+@$ref_name}"
    git clone --filter=blob:none --depth 1 --sparse \
        "https://github.com/$owner/$repository.git" "$source_tmp/repository"

    if [[ -n "$ref_name" ]]; then
        git -C "$source_tmp/repository" fetch --depth 1 origin "$ref_name"
        git -C "$source_tmp/repository" checkout --detach FETCH_HEAD
    fi
    git -C "$source_tmp/repository" sparse-checkout set --cone "$subdir"

    if [[ ! -f "$source_tmp/repository/$subdir/CMakeLists.txt" ]]; then
        echo "Collection package has no CMakeLists.txt: $owner/$repository/$subdir" >&2
        return 1
    fi

    mkdir -p "$plugin_dir"
    cp -a "$source_tmp/repository/$subdir/." "$plugin_dir/"
    local revision
    revision="$(git -C "$source_tmp/repository" rev-parse HEAD)"
    {
        printf 'repository=%s/%s\n' "$owner" "$repository"
        printf 'path=%s\n' "$subdir"
        printf 'revision=%s\n' "$revision"
    } > "$marker"

    rm -rf -- "$source_tmp"
    source_tmp=""
}

for plugin in "$@"; do
    if [[ "$plugin" == *@* ]]; then
        slug="${plugin%@*}"
        branch="${plugin##*@}"
    else
        slug="$plugin"
        branch=''
    fi

    if [[ "$slug" == */*/* ]]; then
        install_collection_package "$slug" "$branch"
        plugin_project="${slug##*/}"
        plugin_dir="plugins/$plugin_project"
    else
        plugin_project="${slug##*/}"
        plugin_dir="plugins/${plugin_project#librime-}"
        if [[ -d "$plugin_dir" ]]; then
            echo "Updating $plugin in $plugin_dir"
            if [[ -n "$branch" ]]; then
                git -C "$plugin_dir" checkout "$branch"
            fi
            git -C "$plugin_dir" pull
        else
            echo "Checking out $plugin to $plugin_dir"
            git clone "${clone_options[@]}" "https://github.com/$slug.git" "$plugin_dir"
            if [[ -n "$branch" ]]; then
                git -C "$plugin_dir" checkout "$branch"
            fi
        fi
        git -C "$plugin_dir" submodule update --init --recursive
    fi

    if [[ -n "${custom_install:-}" ]]; then
        "$custom_install" "$plugin" "$plugin_dir"
    fi
done
