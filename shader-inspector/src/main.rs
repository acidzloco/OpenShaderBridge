use std::fs;
use std::path::{Path, PathBuf};
use std::process;
use std::collections::HashMap;

use anyhow::{Context, Result};
use clap::{Parser, ValueEnum};
use serde::{Deserialize, Serialize};
use walkdir::WalkDir;
use regex::Regex;

#[derive(Debug, Clone, Copy, PartialEq, Eq, ValueEnum, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
enum OutputFormat {
    Text,
    Json,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, ValueEnum, Serialize, Deserialize, Default)]
#[serde(rename_all = "lowercase")]
enum Severity {
    Critical,
    Warning,
    #[default]
    Info,
}

impl std::fmt::Display for Severity {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Severity::Critical => write!(f, "CRITICAL"),
            Severity::Warning => write!(f, "WARNING"),
            Severity::Info => write!(f, "INFO"),
        }
    }
}

#[derive(Debug, Serialize, Deserialize, Default)]
struct CompatibilityRule {
    pattern: String,
    feature_name: String,
    severity: Severity,
    pascal_fix: String,
    category: String,
    #[serde(default)]
    is_regex: bool,
}

#[derive(Debug, Serialize, Deserialize)]
struct Issue {
    file: String,
    line: usize,
    column: usize,
    rule: String,
    feature_name: String,
    severity: Severity,
    matched_text: String,
    pascal_fix: String,
    category: String,
}

#[derive(Debug, Serialize, Deserialize)]
struct FileReport {
    file: String,
    issues: Vec<Issue>,
    issue_count: usize,
}

#[derive(Debug, Serialize, Deserialize)]
struct ScanReport {
    target: String,
    files_scanned: usize,
    files_skipped: usize,
    total_issues: usize,
    issues_by_severity: HashMap<String, usize>,
    issues_by_category: HashMap<String, usize>,
    files: Vec<FileReport>,
}

#[derive(Parser, Debug)]
#[command(name = "shader-inspector", version, about = "Pascal (GTX 1080 Ti) Compatibility Scanner for DXIL/SPIR-V/HLSL")]
struct Args {
    /// Input file or directory to scan
    #[arg(value_name = "PATH")]
    path: PathBuf,

    /// Output format
    #[arg(short, long, value_enum, default_value = "text")]
    format: OutputFormat,

    /// Recursively scan directories
    #[arg(short, long)]
    recursive: bool,

    /// Only show issues at or above this severity
    #[arg(short, long, value_enum)]
    min_severity: Option<Severity>,

    /// Filter by category (wave, mesh, dxr, precision, all)
    #[arg(short, long)]
    category: Option<String>,

    /// Output file (stdout if not specified)
    #[arg(short, long)]
    output: Option<PathBuf>,

    /// Fail with exit code 1 if any issues found
    #[arg(long)]
    fail_on_issues: bool,
}

fn main() -> Result<()> {
    let args = Args::parse();

    // Build compatibility rules
    let rules = build_rules();

    // Collect files to scan
    let files = collect_files(&args.path, args.recursive)
        .with_context(|| format!("Failed to collect files from {}", args.path.display()))?;

    if files.is_empty() {
        eprintln!("No files found to scan at {}", args.path.display());
        process::exit(1);
    }

    // Scan all files
    let mut all_file_reports = Vec::new();
    let mut total_issues = 0;
    let mut issues_by_severity: HashMap<String, usize> = HashMap::new();
    let mut issues_by_category: HashMap<String, usize> = HashMap::new();
    let mut files_scanned = 0;
    let mut files_skipped = 0;

    for file_path in &files {
        // Read as binary first to handle potential binary .dxil files
        let bytes = match fs::read(file_path) {
            Ok(b) => b,
            Err(e) => {
                eprintln!("Warning: Failed to read {}: {}", file_path.display(), e);
                files_skipped += 1;
                continue;
            }
        };

        // Try to decode as UTF-8; skip binary files gracefully
        let content = match String::from_utf8(bytes) {
            Ok(s) => s,
            Err(_) => {
                let fname = file_path.file_name().and_then(|n| n.to_str()).unwrap_or("");
                if fname.to_lowercase().ends_with(".dxil") || fname.to_lowercase().ends_with(".spv") {
                    eprintln!("Warning: Skipping binary file {} (not UTF-8 text disassembly)", file_path.display());
                } else {
                    eprintln!("Warning: Skipping non-UTF-8 file {}", file_path.display());
                }
                files_skipped += 1;
                continue;
            }
        };

        let file_report = scan_file(file_path, &content, &rules, args.min_severity, args.category.as_deref())?;

        total_issues += file_report.issue_count;
        for issue in &file_report.issues {
            *issues_by_severity.entry(issue.severity.to_string()).or_insert(0) += 1;
            *issues_by_category.entry(issue.category.clone()).or_insert(0) += 1;
        }
        all_file_reports.push(file_report);
        files_scanned += 1;
    }

    // If no parseable shader text files were scanned, exit non-zero with clear message
    if files_scanned == 0 {
        eprintln!("Error: 0 parseable shader text files scanned (all {} files were skipped as binary/non-UTF-8)", files_skipped);
        process::exit(1);
    }

    // Build final report
    let report = ScanReport {
        target: args.path.display().to_string(),
        files_scanned,
        files_skipped,
        total_issues,
        issues_by_severity,
        issues_by_category,
        files: all_file_reports,
    };

    // Output
    let output = match args.format {
        OutputFormat::Json => serde_json::to_string_pretty(&report)?,
        OutputFormat::Text => format_text_report(&report),
    };

    if let Some(output_path) = args.output {
        fs::write(&output_path, output)
            .with_context(|| format!("Failed to write output to {}", output_path.display()))?;
        println!("Report written to {}", output_path.display());
    } else {
        println!("{}", output);
    }

    if args.fail_on_issues && total_issues > 0 {
        process::exit(1);
    }

    Ok(())
}

fn build_rules() -> Vec<CompatibilityRule> {
    vec![
        // Wave Intrinsics - Wave64 (AMD RDNA) - CRITICAL for Pascal
        // Matches: wavesize(64), wavesize=64, WaveSize=64 (dxc -Fc output), wavesize 64
        CompatibilityRule {
            pattern: "wavesize\\s*[=:]\\s*64|WaveSize\\s*[=:]\\s*64|wavesize\\s*\\(\\s*64\\s*\\)|WaveSize\\s*\\(\\s*64\\s*\\)".to_string(),
            feature_name: "AMD RDNA Wave64 Execution".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Rewrite threadgroup shared memory indexing for NVIDIA Wave32; use WaveGetLaneIndex/WaveGetLaneCount".to_string(),
            category: "wave".to_string(),
            is_regex: true,
        },
        // Wave32 ops SUPPORTED on Pascal (measured via ID3D12Device::CheckFeatureSupport: D3D12_FEATURE_DATA_D3D12_OPTIONS7 -> WaveOps=TRUE, MinWaveSize=32, MaxWaveSize=32; D3D12_FEATURE_DATA_D3D12_OPTIONS13 -> HighestShaderModel=6.8) - downgrade to Info/Warning
        CompatibilityRule {
            pattern: "dx.op.wavereadlaneat".to_string(),
            feature_name: "WaveReadLaneAt Intrinsic".to_string(),
            severity: Severity::Info,
            pascal_fix: "Supported on Pascal (Wave32 native); verify no 64-lane assumption".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.wavereadlanefirst".to_string(),
            feature_name: "WaveReadLaneFirst Intrinsic".to_string(),
            severity: Severity::Info,
            pascal_fix: "Supported on Pascal (Wave32); verify no 64-lane assumption".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.waveactiveallequal".to_string(),
            feature_name: "WaveActiveAllEqual Intrinsic".to_string(),
            severity: Severity::Info,
            pascal_fix: "Supported on Pascal (Wave32); verify no 64-lane assumption".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.waveactiveanytrue".to_string(),
            feature_name: "WaveActiveAnyTrue Intrinsic".to_string(),
            severity: Severity::Info,
            pascal_fix: "Supported on Pascal (Wave32); verify no 64-lane assumption".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.waveactivealltrue".to_string(),
            feature_name: "WaveActiveAllTrue Intrinsic".to_string(),
            severity: Severity::Info,
            pascal_fix: "Supported on Pascal (Wave32); verify no 64-lane assumption".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.waveactivebit".to_string(),
            feature_name: "WaveActiveBit Intrinsic (Bitwise Ops)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Emulate bitwise ballot/popcount via shared memory; Pascal lacks native ballot".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.waveprefix".to_string(),
            feature_name: "WavePrefix Intrinsic (Scan/Reduce)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Implement inclusive/exclusive scan in shared memory; use warp-synchronous algorithms".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.wavematch".to_string(),
            feature_name: "WaveMatch Intrinsic".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Emulate via shared memory ballot + find first set bit".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.wavemultiprefix".to_string(),
            feature_name: "WaveMultiPrefix Intrinsic".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Multi-component scan not natively supported; serialize via shared memory".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        // NEW: Wave64 detection via lane count & ballot - CRITICAL (Wave64 not supported)
        CompatibilityRule {
            pattern: "dx.op.wavegetlanecount".to_string(),
            feature_name: "WaveGetLaneCount (Wave64 Detection)".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Check for == 64 branch; NVIDIA returns 32".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.wavegetlaneindex".to_string(),
            feature_name: "WaveGetLaneIndex Intrinsic".to_string(),
            severity: Severity::Info,
            pascal_fix: "Available on Pascal (Wave32); verify no 64-lane assumption".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.waveactiveballot".to_string(),
            feature_name: "WaveActiveBallot Intrinsic".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Supported (WaveOps = TRUE; native-vs-emulated not exposed by D3D12 API); check for 64-lane assumption".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },

        // Mesh Shaders - CRITICAL (not supported on Pascal)
        CompatibilityRule {
            pattern: "dispatchmesh".to_string(),
            feature_name: "DirectX 12 Ultimate Mesh Shaders".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Fallback to traditional Input Assembler (IA) + Vertex Shader pipeline; expand meshlet to indexed triangles".to_string(),
            category: "mesh".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "setmeshoutputcounts".to_string(),
            feature_name: "Mesh Shader Output Count Control".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Not applicable on Pascal; vertex count determined by IA index buffer".to_string(),
            category: "mesh".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "mesh shader".to_string(),
            feature_name: "Mesh Shader Stage Declaration".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Rewrite as Vertex Shader + optional Geometry Shader for amplification".to_string(),
            category: "mesh".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "amplification shader".to_string(),
            feature_name: "Amplification Shader Stage Declaration".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Remove; implement instance culling in CPU or compute shader pre-pass".to_string(),
            category: "mesh".to_string(),
            is_regex: false,
        },

        // Hardware Ray Tracing (DXR) - CRITICAL
        CompatibilityRule {
            pattern: "traceray".to_string(),
            feature_name: "Hardware Ray Tracing (DXR) TraceRay".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; stub ray query or route to screen-space / shadow-map fallback pass; no BVH traversal".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "reporthit".to_string(),
            feature_name: "DXR ReportHit (Any-Hit Shader)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; move hit logic to closest-hit equivalent or screen-space approximation".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "ignorehit".to_string(),
            feature_name: "DXR IgnoreHit (Any-Hit Shader)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; filter geometry in acceleration structure build or CPU-side".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "callshader".to_string(),
            feature_name: "DXR CallShader (Callable Shader)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; inline callable logic or use function calls; no shader table on Pascal".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "rayquery".to_string(),
            feature_name: "DXR 1.1 RayQuery Inline Ray Tracing".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; replace with screen-space ray marching or pre-baked distance fields".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "accelerationstructure".to_string(),
            feature_name: "DXR Acceleration Structure (BLAS/TLAS)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no HW BVH; use CPU-built BVH or spatial hash grid in compute shader".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "raytracing pipeline".to_string(),
            feature_name: "Ray Tracing Pipeline State Object".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; not supported; use graphics/compute pipeline with fallback shaders".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },

        // Variable Rate Shading (VRS) - WARNING
        CompatibilityRule {
            pattern: "shadingrate".to_string(),
            feature_name: "Variable Rate Shading (VRS)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Pascal supports coarse pixel shading via NVAPI only; default to 1x1 shading rate".to_string(),
            category: "vrs".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.shadingrate".to_string(),
            feature_name: "VRS Shading Rate Intrinsic".to_string(),
            severity: Severity::Warning,
            pascal_fix: "No standard VRS on Pascal; ignore or emulate via render target resolution scaling".to_string(),
            category: "vrs".to_string(),
            is_regex: false,
        },

        // Sampler Feedback - WARNING
        CompatibilityRule {
            pattern: "samplerfeedback".to_string(),
            feature_name: "Sampler Feedback (Texture Streaming)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Implement mip-level tracking manually via compute shader; no HW feedback map".to_string(),
            category: "sampler_feedback".to_string(),
            is_regex: false,
        },

        // FP16 / min16float - INFO (performance, not correctness)
        CompatibilityRule {
            pattern: "min16float".to_string(),
            feature_name: "Native FP16 Half-Precision Math".to_string(),
            severity: Severity::Info,
            pascal_fix: "Pascal emulates FP16 at 1:64 rate via FP32; promote hot loops to full FP32 for perf".to_string(),
            category: "precision".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "min16int".to_string(),
            feature_name: "Native 16-bit Integer Math".to_string(),
            severity: Severity::Info,
            pascal_fix: "Pascal lacks native 16-bit ALU; promote to 32-bit integer ops".to_string(),
            category: "precision".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "min10float".to_string(),
            feature_name: "10-bit Float Format".to_string(),
            severity: Severity::Info,
            pascal_fix: "Not natively supported; expand to FP16/FP32".to_string(),
            category: "precision".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "f16tof32|f32tof16".to_string(),
            feature_name: "Explicit FP16/FP32 Conversion".to_string(),
            severity: Severity::Info,
            pascal_fix: "Conversions emulate via FP32; ensure no precision-critical path depends on FP16 denorm handling".to_string(),
            category: "precision".to_string(),
            is_regex: false,
        },

        // Shader Model 6.6+ Features - WARNING
        CompatibilityRule {
            pattern: "dx.op.quad".to_string(),
            feature_name: "Quad Operations (Shader Model 6.6+)".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Emulate quad read/swap via cross-lane shared memory; Pascal lacks quad ops".to_string(),
            category: "sm66".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dx.op.helperlane".to_string(),
            feature_name: "Helper Lane Intrinsics".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Helper lane detection not exposed; assume all lanes active in pixel shader".to_string(),
            category: "sm66".to_string(),
            is_regex: false,
        },
        // NEW: HLSL HelperLane() form
        CompatibilityRule {
            pattern: "helperlane()".to_string(),
            feature_name: "HelperLane HLSL Intrinsic".to_string(),
            severity: Severity::Warning,
            pascal_fix: "Not exposed on Pascal; assume all lanes active".to_string(),
            category: "sm66".to_string(),
            is_regex: false,
        },
        // NEW: QuadReadLaneAt
        CompatibilityRule {
            pattern: "quadreadlaneat".to_string(),
            feature_name: "QuadReadLaneAt Intrinsic".to_string(),
            severity: Severity::Warning,
            pascal_fix: "No native quad ops on Pascal; emulate via shared memory".to_string(),
            category: "sm66".to_string(),
            is_regex: false,
        },

        // Resource Binding / Descriptor Indexing - WARNING (Tier 3 bindless SUPPORTED on Pascal)
        CompatibilityRule {
            pattern: "nonuniformresourceindex".to_string(),
            feature_name: "Non-Uniform Resource Indexing (Bindless)".to_string(),
            severity: Severity::Info,
            pascal_fix: "Pascal supports Tier 3 bindless (ResourceBindingTier = Tier_3); verify uniform index usage for compat".to_string(),
            category: "bindless".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "resourcedescriptorheap".to_string(),
            feature_name: "Descriptor Heap Indexing".to_string(),
            severity: Severity::Info,
            pascal_fix: "Pascal supports Tier 3 bindless; limited only by root signature layout".to_string(),
            category: "bindless".to_string(),
            is_regex: false,
        },

        // Work Graphs (Shader Model 6.8) - CRITICAL
        CompatibilityRule {
            pattern: "workgraph".to_string(),
            feature_name: "Shader Model 6.8 Work Graphs".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Not supported; restructure as compute shader dispatch chain with UAV barriers".to_string(),
            category: "workgraph".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "dispatchgraph".to_string(),
            feature_name: "Work Graph Dispatch".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Replace with explicit Dispatch + UAV barrier sequence".to_string(),
            category: "workgraph".to_string(),
            is_regex: false,
        },

        // SPIR-V Vulkan Ray Tracing - WARNING (RaytracingTier 1.0 driver fallback runs slowly on Pascal)
        CompatibilityRule {
            pattern: "optraceraykhr".to_string(),
            feature_name: "Vulkan OpTraceRayKHR".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no HW RT; use screen-space fallback".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "oprayquery".to_string(),
            feature_name: "Vulkan RayQuery Ops".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no inline RT; replace with ray marching".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "opbuildaccelerationstructurekhr".to_string(),
            feature_name: "Vulkan AS Build".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no HW BVH build; CPU-side only".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "optypeaccelerationstructurekhr".to_string(),
            feature_name: "Vulkan Acceleration Structure Type".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no HW AS support on Pascal".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "optyperequerykhr".to_string(),
            feature_name: "Vulkan RayQuery Type".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no inline RT support on Pascal".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "opentrypoint.*(raygenerationkhr|misskhr|closesthitkhr|anyhitkhr|intersectionkhr)".to_string(),
            feature_name: "Vulkan RT Pipeline Stages".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no RT pipeline; use graphics/compute".to_string(),
            category: "dxr".to_string(),
            is_regex: true,
        },
        CompatibilityRule {
            pattern: "opreporthitkhr".to_string(),
            feature_name: "Vulkan OpReportHitKHR".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no any-hit shader on Pascal".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "opignorehitkhr".to_string(),
            feature_name: "Vulkan OpIgnoreHitKHR".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no any-hit shader on Pascal".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "opexecutecallablekhr".to_string(),
            feature_name: "Vulkan OpExecuteCallableKHR".to_string(),
            severity: Severity::Warning,
            pascal_fix: "RaytracingTier 1.0 driver fallback runs slowly on Pascal; no callable shaders on Pascal".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },

        // SPIR-V Vulkan Mesh Shader - CRITICAL
        CompatibilityRule {
            pattern: "opentrypoint meshext".to_string(),
            feature_name: "Vulkan Mesh Shader Entry".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Rewrite as VS+GS".to_string(),
            category: "mesh".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "opsetmeshoutputsext".to_string(),
            feature_name: "Vulkan Mesh Output".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Not supported on Pascal".to_string(),
            category: "mesh".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "spv_ext_mesh_shader".to_string(),
            feature_name: "Vulkan Mesh Shader Extension".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Extension not supported on Pascal".to_string(),
            category: "mesh".to_string(),
            is_regex: false,
        },

        // SPIR-V Subgroup / Non-Uniform - WARNING (Pascal has no native subgroup; emulated)
        CompatibilityRule {
            pattern: "opgroupnonuniform".to_string(),
            feature_name: "Vulkan Subgroup Non-Uniform Ops".to_string(),
            severity: Severity::Warning,
            pascal_fix: "No native subgroup support on Pascal; emulate via shared memory".to_string(),
            category: "wave".to_string(),
            is_regex: false,
        },
        CompatibilityRule {
            pattern: "spv_khr_ray_tracing".to_string(),
            feature_name: "Vulkan Ray Tracing Extension".to_string(),
            severity: Severity::Critical,
            pascal_fix: "Extension not supported on Pascal".to_string(),
            category: "dxr".to_string(),
            is_regex: false,
        },
    ]
}

fn collect_files(path: &Path, recursive: bool) -> Result<Vec<PathBuf>> {
    let mut files = Vec::new();

    if path.is_file() {
        if is_shader_file(path) {
            files.push(path.to_path_buf());
        }
    } else if path.is_dir() {
        let walker = if recursive {
            WalkDir::new(path).into_iter()
        } else {
            WalkDir::new(path).max_depth(1).into_iter()
        };

        for entry in walker.filter_map(Result::ok) {
            let path = entry.path();
            if path.is_file() && is_shader_file(path) {
                files.push(path.to_path_buf());
            }
        }
    }

    Ok(files)
}

fn is_shader_file(path: &Path) -> bool {
    let file_name = path.file_name().and_then(|n| n.to_str()).unwrap_or("");
    let file_name_lower = file_name.to_lowercase();

    // Accept specific shader file patterns
    if file_name_lower.ends_with(".dxil.txt") || file_name_lower.ends_with(".spv.txt") {
        return true;
    }

    // Accept standard shader extensions
    if let Some(ext) = path.extension().and_then(|e| e.to_str()) {
        matches!(ext.to_lowercase().as_str(), "dxil" | "spv" | "spirv" | "hlsl" | "glsl" | "asm" | "disasm")
    } else {
        false
    }
}

fn normalize_line(line: &str) -> String {
    // Collapse whitespace, remove spaces around punctuation, and convert to lowercase
    // This handles: "WaveSize ( 64 )" -> "wavesize(64)"
    let collapsed: String = line.split_whitespace().collect::<Vec<_>>().join(" ");
    // Remove spaces around parentheses, brackets, commas
    let no_space_paren = collapsed
        .replace(" ( ", "(")
        .replace(" (", "(")
        .replace("( ", "(")
        .replace(" ) ", ")")
        .replace(" )", ")")
        .replace(") ", ")")
        .replace(" , ", ",")
        .replace(" ,", ",")
        .replace(", ", ",")
        .replace(" { ", "{")
        .replace(" {", "{")
        .replace("{ ", "{")
        .replace(" } ", "}")
        .replace(" }", "}")
        .replace("} ", "}");
    no_space_paren.to_ascii_lowercase()
}

fn scan_file(
    file_path: &Path,
    content: &str,
    rules: &[CompatibilityRule],
    min_severity: Option<Severity>,
    category_filter: Option<&str>,
) -> Result<FileReport> {
    let mut issues = Vec::new();

    // Pre-compile regex rules
    let mut compiled_regexes: HashMap<usize, Regex> = HashMap::new();
    for (idx, rule) in rules.iter().enumerate() {
        if rule.is_regex {
            let pattern = format!("(?i){}", rule.pattern); // case-insensitive flag
            if let Ok(re) = Regex::new(&pattern) {
                compiled_regexes.insert(idx, re);
            } else {
                eprintln!("Warning: Failed to compile regex for rule '{}': {}", rule.feature_name, rule.pattern);
            }
        }
    }

    for (line_num, line) in content.lines().enumerate() {
        let normalized_line = normalize_line(line);
        let line_lower = line.to_ascii_lowercase();

        for (rule_idx, rule) in rules.iter().enumerate() {
            let category_match = category_filter.map_or(true, |cat| rule.category == cat || cat == "all");
            let severity_match = min_severity.map_or(true, |min_sev| rule.severity as u8 <= min_sev as u8);

            if !category_match || !severity_match {
                continue;
            }

            let matched = if rule.is_regex {
                // For regex rules, run on the original line (lowercase) for accurate positions
                if let Some(re) = compiled_regexes.get(&rule_idx) {
                    if let Some(m) = re.find(&line_lower) {
                        Some((m.start(), m.end()))
                    } else {
                        None
                    }
                } else {
                    None
                }
            } else {
                // Literal string matching (case-insensitive, whitespace-normalized)
                normalized_line.find(&rule.pattern.to_ascii_lowercase()).map(|start| (start, start + rule.pattern.len()))
            };

            if let Some((start, end)) = matched {
                // For regex: start/end are positions in line_lower (same byte indices as original line for ASCII)
                // For literal: start/end are positions in normalized_line, need to map to original
                let (col, matched_text) = if rule.is_regex {
                    // Regex matched on line_lower, which has same byte indices as line for ASCII
                    // Extract from original line at those byte positions, ensuring char boundaries
                    let mut start_idx = start;
                    while start_idx < line.len() && !line.is_char_boundary(start_idx) {
                        start_idx += 1;
                    }
                    let mut end_idx = end.min(line.len());
                    while end_idx > start_idx && !line.is_char_boundary(end_idx) {
                        end_idx -= 1;
                    }
                    (start, line[start_idx..end_idx].to_string())
                } else {
                    // Literal matched on normalized_line; find approximate position in original
                    let mut col = line_lower.find(&rule.pattern.to_ascii_lowercase()).unwrap_or(0);
                    // Use match length from normalized positions
                    let match_len = end.saturating_sub(start);
                    let slice_end = (col + match_len).min(line.len());
                    // Back up col to valid char boundary (DeepSeek's fix)
                    while col > 0 && !line.is_char_boundary(col) {
                        col -= 1;
                    }
                    let mut start_idx = col;
                    while start_idx < line.len() && !line.is_char_boundary(start_idx) {
                        start_idx += 1;
                    }
                    let mut end_idx = slice_end;
                    while end_idx > start_idx && !line.is_char_boundary(end_idx) {
                        end_idx -= 1;
                    }
                    (col, line[start_idx..end_idx].to_string())
                };

                issues.push(Issue {
                    file: file_path.display().to_string(),
                    line: line_num + 1,
                    column: col + 1,
                    rule: rule.pattern.clone(),
                    feature_name: rule.feature_name.clone(),
                    severity: rule.severity,
                    matched_text,
                    pascal_fix: rule.pascal_fix.clone(),
                    category: rule.category.clone(),
                });
            }
        }
    }

    Ok(FileReport {
        file: file_path.display().to_string(),
        issue_count: issues.len(),
        issues,
    })
}

fn format_text_report(report: &ScanReport) -> String {
    let mut out = String::new();
    out.push_str(&format!("=== OpenShaderBridge: Pascal (GTX 1080 Ti) Compatibility Audit ===\n"));
    out.push_str(&format!("Target: {}\n", report.target));
    out.push_str(&format!("Files scanned: {}\n", report.files_scanned));
    if report.files_skipped > 0 {
        out.push_str(&format!("Files skipped (binary/non-UTF-8): {}\n", report.files_skipped));
    }
    out.push_str(&format!("Total issues: {}\n\n", report.total_issues));

    if !report.issues_by_severity.is_empty() {
        out.push_str("Issues by severity:\n");
        for (sev, count) in &report.issues_by_severity {
            out.push_str(&format!("  {}: {}\n", sev, count));
        }
        out.push('\n');
    }

    if !report.issues_by_category.is_empty() {
        out.push_str("Issues by category:\n");
        for (cat, count) in &report.issues_by_category {
            out.push_str(&format!("  {}: {}\n", cat, count));
        }
        out.push('\n');
    }

    for file_report in &report.files {
        if file_report.issue_count == 0 {
            continue;
        }
        out.push_str(&format!("--- {} ({} issues) ---\n", file_report.file, file_report.issue_count));
        for issue in &file_report.issues {
            out.push_str(&format!(
                "[{}] Line {}, Col {}: {} (`{}`)\n   Category: {}\n   Fix: {}\n\n",
                issue.severity,
                issue.line,
                issue.column,
                issue.feature_name,
                issue.matched_text,
                issue.category,
                issue.pascal_fix
            ));
        }
    }

    if report.total_issues == 0 {
        out.push_str("PASS: No Pascal-breaking instructions detected. Ready for GTX 1080 Ti test!\n");
    }

    out
}