#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "$SCRIPT_DIR/.." && pwd)
SUBPROJECTS=(
  computational_geometry
  concurrent_queue
  conn_util
  immutable_container
  redis
)

usage() {
  cat <<'EOF'
Usage:
  scripts/lint.sh format [paths...]
  scripts/lint.sh check-format [paths...]
  scripts/lint.sh gen-compdb [build_dir]
  scripts/lint.sh check-tidy [build_dir] [paths...]
  scripts/lint.sh all [build_dir] [paths...]
EOF
}

find_llvm_tool() {
  local env_var="$1"
  local tool_name="$2"
  local allow_xcrun="$3"
  local install_hint="$4"
  local override="${!env_var:-}"

  if [ -n "$override" ]; then
    if [ -x "$override" ] || command -v "$override" >/dev/null 2>&1; then
      printf '%s\n' "$override"
      return 0
    fi
    echo "Error: ${env_var}='${override}' is not executable.${install_hint}" >&2
    return 1
  fi

  local candidates=(
    "$(command -v "$tool_name" 2>/dev/null || true)"
    "/opt/homebrew/opt/llvm/bin/$tool_name"
    "/usr/local/opt/llvm/bin/$tool_name"
  )
  if [ "$allow_xcrun" = "1" ]; then
    candidates+=("$(xcrun -f "$tool_name" 2>/dev/null || true)")
  fi

  local candidate
  for candidate in "${candidates[@]}"; do
    if [ -n "$candidate" ] && [ -x "$candidate" ]; then
      printf '%s\n' "$candidate"
      return 0
    fi
  done

  echo "Error: $tool_name not found.${install_hint} Or set ${env_var}=/path/to/${tool_name}." >&2
  return 1
}

find_clang_format() {
  find_llvm_tool CLANG_FORMAT clang-format 1 \
    " Install LLVM/clang-format or Xcode Command Line Tools."
}

find_clang_tidy() {
  find_llvm_tool CLANG_TIDY clang-tidy 0 \
    " Install it via 'brew install llvm' (macOS) or 'apt install clang-tidy' (Linux)."
}

load_strict_warn_flags() {
  local werror="${1:-0}"
  env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL \
    make -s --no-print-directory -C "$REPO_ROOT" -f - print-strict-warn-flags "WERROR=$werror" <<'EOF'
include mk/common.mk
print-strict-warn-flags:
	@printf '%s\n' $(STRICT_WARN_FLAGS)
EOF
}

detect_jobs() {
  if [ -n "${LINT_JOBS:-}" ]; then
    printf '%s\n' "$LINT_JOBS"
    return 0
  fi
  if command -v sysctl >/dev/null 2>&1; then
    sysctl -n hw.ncpu 2>/dev/null || echo 4
  elif command -v nproc >/dev/null 2>&1; then
    nproc 2>/dev/null || echo 4
  else
    echo 4
  fi
}

collect_files_from_targets() {
  local mode="$1"
  shift

  python3 - "$REPO_ROOT" "$mode" "${SUBPROJECTS[@]}" -- "$@" <<'PY'
import os
import sys

repo_root = os.path.realpath(sys.argv[1])
mode = sys.argv[2]
sep = sys.argv.index("--")
subprojects = sys.argv[3:sep]
targets = sys.argv[sep + 1:]

exts = (".cpp", ".h") if mode == "format" else (".cpp",)
excluded_rel = {
    os.path.normpath("concurrent_queue/include/concurrent_queue/moodycamel.h"),
}
allowed_subdirs = {"include", "src", "tests", "benchmarks"}

def is_excluded(path):
    real = os.path.realpath(path)
    try:
        rel = os.path.normpath(os.path.relpath(real, repo_root))
    except ValueError:
        return False
    if rel in excluded_rel:
        return True
    parts = rel.split(os.sep)
    if parts and parts[0] == "thirdparty":
        return True
    return False

results = []
if not targets:
    for sub in subprojects:
        for child in ("include", "src", "tests", "benchmarks"):
            base = os.path.join(repo_root, sub, child)
            if not os.path.isdir(base):
                continue
            for root, dirs, files in os.walk(base):
                dirs.sort()
                for name in sorted(files):
                    if name.endswith(exts):
                        full = os.path.join(root, name)
                        if not is_excluded(full):
                            results.append(full)
else:
    for target in targets:
        if os.path.isdir(target):
            target_abs = os.path.abspath(target)
            for root, dirs, files in os.walk(target_abs):
                dirs[:] = sorted(
                    d for d in dirs
                    if d != ".git" and not d.startswith("build")
                )
                rel_from_target = os.path.relpath(root, target_abs)
                if rel_from_target != ".":
                    top = rel_from_target.split(os.sep)[0]
                    if top not in allowed_subdirs and os.path.basename(target_abs) in subprojects:
                        continue
                for name in sorted(files):
                    if name.endswith(exts):
                        full = os.path.join(root, name)
                        if not is_excluded(full):
                            results.append(full)
        else:
            results.append(os.path.abspath(target))

for item in sorted(dict.fromkeys(results)):
    print(item)
PY
}

cmd_gen_compdb() {
  local build_dir="${1:-$REPO_ROOT/build}"
  local cxx_bin="${CXX:-g++}"
  local sdk_path=""
  if [ "$(uname -s)" = "Darwin" ] && command -v xcrun >/dev/null 2>&1; then
    sdk_path=$(xcrun --show-sdk-path 2>/dev/null || true)
  fi

  local warn_flags_output
  warn_flags_output=$(load_strict_warn_flags 0)
  local warn_flags=()
  while IFS= read -r flag; do
    [ -n "$flag" ] && warn_flags+=("$flag")
  done <<< "$warn_flags_output"
  if [ "${#warn_flags[@]}" -eq 0 ]; then
    echo "Error: failed to load STRICT_WARN_FLAGS from mk/common.mk." >&2
    return 1
  fi

  mkdir -p "$build_dir"
  python3 - "$REPO_ROOT" "$build_dir" "$cxx_bin" "$sdk_path" "${warn_flags[@]}" <<'PY'
import glob
import json
import os
import shlex
import sys

repo_root, build_dir, cxx_bin, sdk_path = sys.argv[1:5]
warn_flags = sys.argv[5:]

specs = [
    ("computational_geometry", ["tests/*.cpp"], []),
    ("concurrent_queue", ["tests/*.cpp"], ["-pthread"]),
    ("concurrent_queue", ["benchmarks/bench_queues.cpp"], ["-pthread", "-DUSE_MUTEX_QUEUE"]),
    ("conn_util", ["src/*.cpp", "tests/*.cpp"], []),
    ("immutable_container", ["tests/*.cpp"], ["-pthread", "-DIMMUTABLE_CONTAINER_ENABLE_TEST_HELPERS"]),
    ("immutable_container", ["benchmarks/*.cpp"], []),
    ("redis", ["tests/*.cpp", "benchmarks/*.cpp"], []),
]

entries = []
for subdir, patterns, extra_flags in specs:
    sub_root = os.path.join(repo_root, subdir)
    include_dir = os.path.join(sub_root, "include")
    files = []
    for pat in patterns:
        files.extend(sorted(glob.glob(os.path.join(sub_root, pat))))
    for src in files:
        args = [cxx_bin, "-std=c++17", "-O2", *warn_flags, f"-I{include_dir}", *extra_flags]
        if sdk_path:
            args.extend(["-isysroot", sdk_path])
        args.extend(["-c", src])
        entries.append({
            "directory": sub_root,
            "command": " ".join(shlex.quote(a) for a in args),
            "file": src,
        })

out_path = os.path.join(build_dir, "compile_commands.json")
rendered = json.dumps(entries, indent=2) + "\n"
if os.path.isfile(out_path):
    with open(out_path, "r", encoding="utf-8") as f:
        if f.read() == rendered:
            sys.exit(0)
with open(out_path, "w", encoding="utf-8") as f:
    f.write(rendered)
PY
}

run_format_action() {
  local action="$1"
  shift

  local cf
  cf=$(find_clang_format)
  local files=()
  while IFS= read -r line; do
    [ -n "$line" ] && files+=("$line")
  done < <(collect_files_from_targets format "$@")
  if [ "${#files[@]}" -eq 0 ]; then
    echo "Error: no C++ files matched for ${action}." >&2
    return 1
  fi

  if [ "$action" = "formatting" ]; then
    "$cf" "--style=file:$REPO_ROOT/.clang-format" -i "${files[@]}"
  elif ! "$cf" "--style=file:$REPO_ROOT/.clang-format" --dry-run -Werror "${files[@]}"; then
    echo "Formatting check failed. Run 'make format' to fix formatting." >&2
    return 1
  fi
}

cmd_format() { run_format_action formatting "$@"; }

cmd_check_format() { run_format_action "format check" "$@"; }

cmd_check_tidy() {
  local build_dir="${1:-$REPO_ROOT/build}"
  if [ "$#" -gt 0 ]; then
    shift
  fi

  local ct
  ct=$(find_clang_tidy)

  local resolved_paths=()
  while IFS= read -r line; do
    resolved_paths+=("$line")
  done < <(python3 -c 'import os, sys; print(os.path.abspath(sys.argv[1])); print(os.path.abspath(sys.argv[2]))' "$build_dir" "$REPO_ROOT/build")
  local resolved_build="${resolved_paths[0]}"
  local default_build="${resolved_paths[1]}"

  if [ "$resolved_build" = "$default_build" ]; then
    cmd_gen_compdb "$resolved_build"
  fi

  if [ ! -f "$resolved_build/compile_commands.json" ]; then
    echo "Error: $resolved_build/compile_commands.json not found. Run 'bash scripts/lint.sh gen-compdb $resolved_build' first." >&2
    return 1
  fi

  local files=()
  while IFS= read -r line; do
    [ -n "$line" ] && files+=("$line")
  done < <(collect_files_from_targets tidy "$@")
  if [ "${#files[@]}" -eq 0 ]; then
    echo "Error: no C++ translation units matched for clang-tidy." >&2
    return 1
  fi

  local sdk_path=""
  if [ "$(uname -s)" = "Darwin" ] && command -v xcrun >/dev/null 2>&1; then
    if ! grep -q -- '-isysroot' "$resolved_build/compile_commands.json"; then
      sdk_path=$(xcrun --show-sdk-path 2>/dev/null || true)
    fi
  fi

  local jobs
  jobs=$(detect_jobs)

  python3 - "$ct" "$resolved_build" "$REPO_ROOT" "$REPO_ROOT/.clang-tidy" "$sdk_path" "$jobs" "${files[@]}" <<'PY'
import concurrent.futures
import os
import subprocess
import sys

ct, build_dir, repo_root, config_file, sdk_path, jobs_str = sys.argv[1:7]
files = sys.argv[7:]
jobs = max(1, int(jobs_str))
repo_root_real = os.path.realpath(repo_root)

base_cmd = [ct, "-p", build_dir, "--quiet"]
if sdk_path:
    base_cmd.extend(["--extra-arg=-isysroot", f"--extra-arg={sdk_path}"])

def run_one(path):
    cmd = list(base_cmd)
    real_path = os.path.realpath(path)
    if os.path.commonpath([repo_root_real, real_path]) != repo_root_real:
        cmd.append(f"--config-file={config_file}")
    cmd.append(path)
    proc = subprocess.run(cmd, capture_output=True, text=True)
    return path, proc.returncode, proc.stdout, proc.stderr

failed = 0
with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
    for path, rc, out, err in pool.map(run_one, files):
        if rc != 0:
            failed += 1
            if out:
                sys.stdout.write(out)
            if err:
                sys.stderr.write(err)

if failed:
    sys.stderr.write(f"clang-tidy failed on {failed}/{len(files)} file(s).\n")
    sys.exit(1)
PY
}

main() {
  if [ "$#" -lt 1 ]; then
    usage >&2
    exit 2
  fi

  local subcmd="$1"
  shift
  case "$subcmd" in
    format)
      cmd_format "$@"
      ;;
    check-format)
      cmd_check_format "$@"
      ;;
    gen-compdb)
      cmd_gen_compdb "$@"
      ;;
    check-tidy)
      cmd_check_tidy "$@"
      ;;
    all)
      local build_dir="${1:-$REPO_ROOT/build}"
      if [ "$#" -gt 0 ]; then
        shift
      fi
      cmd_check_format "$@"
      cmd_check_tidy "$build_dir" "$@"
      ;;
    *)
      usage >&2
      exit 2
      ;;
  esac
}

main "$@"
