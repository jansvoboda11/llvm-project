//===- cc1depscan_main.cpp - Clang CC1 Dependency Scan Tool --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This is the `-cc1depscan` tool: given a `-cc1` command line (via
// `-cc1-args`), scan it for dependencies, canonicalize the invocation to
// replay against the resulting CAS include-tree, and emit a new `-cc1`
// command line (as a response file) for the driver to execute instead.
//
// This is a scoped-down port of swift-llvm's cc1depscan_main.cpp /
// cc1depscand_main.cpp pair. Only the client-side, synchronous, in-process
// scan path is ported here (what upstream calls the "inline" scan, i.e.
// `-fdepscan=inline`). Specifically NOT ported, and tracked for the
// scan-daemon stage of the upstreaming plan (Stage 4):
//
//   - `-fdepscan=daemon` and all daemon-sharing options (`-fdepscan-daemon=`,
//     `-fdepscan-share*`, `-fdepscan-prefix-map*`). These aren't even
//     defined in Options.td in this tree (see the "CAS Options" section) --
//     see scanAndUpdateCC1() below for how a `-fdepscan=daemon` request is
//     rejected with a clear diagnostic rather than silently mishandled.
//   - The process-ancestry machinery (ProcessAncestorIterator) and
//     makeDepscanDaemonKey/Path, used upstream only to pick a daemon to
//     connect to.
//   - The entire "Server-Side Code" half of the upstream file: ScanServer,
//     cc1depscand_main, and the out-of-process scan-daemon protocol
//     (cc1depscanProtocol.h). This is a separate tool (`cc1depscand`)
//     upstream-side and doesn't exist in this tree at all.
//
// This split is clean: the scan-then-emit-replay-invocation logic below has
// no dependency on the daemon machinery other than choosing not to go down
// that path, which is why this is one commit rather than needing to be
// split further.
//
//===----------------------------------------------------------------------===//

#include "clang/Basic/DiagnosticCAS.h"
#include "clang/Basic/DiagnosticDriver.h"
#include "clang/Basic/DiagnosticFrontend.h"
#include "clang/Basic/Stack.h"
#include "clang/Config/config.h"
#include "clang/DependencyScanning/DependencyScanningService.h"
#include "clang/DependencyScanning/ScanAndUpdateArgs.h"
#include "clang/Frontend/CompileJobCacheKey.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Frontend/TextDiagnosticPrinter.h"
#include "clang/Frontend/Utils.h"
#include "clang/Options/Options.h"
#include "clang/Tooling/DependencyScanningTool.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CAS/ActionCache.h"
#include "llvm/CAS/CASProvidingFileSystem.h"
#include "llvm/CAS/ObjectStore.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/IOSandbox.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/ScopedDurationTimer.h"
#include "llvm/Support/VirtualOutputBackends.h"
#include "llvm/Support/raw_ostream.h"
#include <optional>

#ifdef CLANG_HAVE_RLIMITS
#include <sys/resource.h>
#endif

using namespace clang;
using namespace llvm::opt;
using llvm::Error;

#ifdef CLANG_HAVE_RLIMITS
#if defined(__linux__) && defined(__PIE__)
static size_t getCurrentStackAllocation() {
  // If we can't compute the current stack usage, allow for 512K of command
  // line arguments and environment.
  size_t Usage = 512 * 1024;
  if (FILE *StatFile = fopen("/proc/self/stat", "r")) {
    // We assume that the stack extends from its current address to the end of
    // the environment space. In reality, there is another string literal (the
    // program name) after the environment, but this is close enough (we only
    // need to be within 100K or so).
    unsigned long StackPtr, EnvEnd;
    // Disable silly GCC -Wformat warning that complains about length
    // modifiers on ignored format specifiers. We want to retain these
    // for documentation purposes even though they have no effect.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat"
#endif
    if (fscanf(StatFile,
               "%*d %*s %*c %*d %*d %*d %*d %*d %*u %*lu %*lu %*lu %*lu %*lu "
               "%*lu %*ld %*ld %*ld %*ld %*ld %*ld %*llu %*lu %*ld %*lu %*lu "
               "%*lu %*lu %lu %*lu %*lu %*lu %*lu %*lu %*llu %*lu %*lu %*d %*d "
               "%*u %*u %*llu %*lu %*ld %*lu %*lu %*lu %*lu %*lu %*lu %lu %*d",
               &StackPtr, &EnvEnd) == 2) {
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
      Usage = StackPtr < EnvEnd ? EnvEnd - StackPtr : StackPtr - EnvEnd;
    }
    fclose(StatFile);
  }
  return Usage;
}

#include <alloca.h>

LLVM_ATTRIBUTE_NOINLINE
static void ensureStackAddressSpace() {
  // Linux kernels prior to 4.1 will sometimes locate the heap of a PIE binary
  // relatively close to the stack (they are only guaranteed to be 128MiB
  // apart). This results in crashes if we happen to heap-allocate more than
  // 128MiB before we reach our stack high-water mark.
  //
  // To avoid these crashes, ensure that we have sufficient virtual memory
  // pages allocated before we start running.
  size_t Curr = getCurrentStackAllocation();
  const int kTargetStack = DesiredStackSize - 256 * 1024;
  if (Curr < kTargetStack) {
    volatile char *volatile Alloc =
        static_cast<volatile char *>(alloca(kTargetStack - Curr));
    Alloc[0] = 0;
    Alloc[kTargetStack - Curr - 1] = 0;
  }
}
#else
static void ensureStackAddressSpace() {}
#endif

/// Attempt to ensure that we have at least 8MiB of usable stack space.
static void ensureSufficientStack() {
  struct rlimit rlim;
  if (getrlimit(RLIMIT_STACK, &rlim) != 0)
    return;

  // Increase the soft stack limit to our desired level, if necessary and
  // possible.
  if (rlim.rlim_cur != RLIM_INFINITY &&
      rlim.rlim_cur < rlim_t(DesiredStackSize)) {
    // Try to allocate sufficient stack.
    if (rlim.rlim_max == RLIM_INFINITY ||
        rlim.rlim_max >= rlim_t(DesiredStackSize))
      rlim.rlim_cur = DesiredStackSize;
    else if (rlim.rlim_cur == rlim.rlim_max)
      return;
    else
      rlim.rlim_cur = rlim.rlim_max;

    if (setrlimit(RLIMIT_STACK, &rlim) != 0 ||
        rlim.rlim_cur != DesiredStackSize)
      return;
  }

  // We should now have a stack of size at least DesiredStackSize. Ensure
  // that we can actually use that much, if necessary.
  ensureStackAddressSpace();
}
#elif defined(_WIN32)
/// Check that we have sufficient stack space on Windows.
/// Note: Unlike Unix, Windows stack size cannot be changed at runtime.
/// It's set at process creation time via the PE header or CreateThread.
static void ensureSufficientStack() {
  // GetCurrentThreadStackLimits requires Windows 8 or later
  ULONG_PTR LowLimit, HighLimit;
  GetCurrentThreadStackLimits(&LowLimit, &HighLimit);

  // Calculate available stack size
  size_t StackSize = HighLimit - LowLimit;

  // If we don't have enough stack space, warn the user
  // We can't increase it dynamically on Windows like we can on Unix
  if (StackSize < DesiredStackSize) {
    llvm::errs() << "Warning: Stack size (" << StackSize
                 << " bytes) is less than desired size (" << DesiredStackSize
                 << " bytes).\n";
    llvm::errs() << "Consider increasing stack size via linker flags "
                 << "(/STACK on MSVC) or executable properties.\n";
  }
}
#else
static void ensureSufficientStack() {}
#endif

//===----------------------------------------------------------------------===//
// Inline (synchronous, in-process) scanning
//===----------------------------------------------------------------------===//

static int scanAndUpdateCC1Inline(
    const char *Exec, ArrayRef<const char *> InputArgs,
    StringRef WorkingDirectory, SmallVectorImpl<const char *> &OutputArgs,
    llvm::function_ref<const char *(const Twine &)> SaveArg,
    const CASOptions &CASOpts, DiagnosticsEngine &Diag, std::string &RootID) {
  auto [DB, Cache] = CASOpts.createDatabases(Diag);
  if (!DB || !Cache)
    return 1;

  dependencies::DependencyScanningServiceOptions Opts;
  Opts.MakeVFS = [DB = DB] {
    auto BypassSandbox = llvm::sys::sandbox::scopedDisable();
    return llvm::cas::createCASProvidingFileSystem(
        DB, llvm::vfs::createPhysicalFileSystem());
  };
  Opts.Compilation = dependencies::IncludeTreeCompilation{CASOpts, DB, Cache};
  Opts.AsCompilation = true;
  dependencies::DependencyScanningService Service(std::move(Opts));
  tooling::DependencyScanningTool Tool(Service);

  std::unique_ptr<DiagnosticOptions> DiagOpts =
      CreateAndPopulateDiagOpts(InputArgs);
  auto DiagsConsumer =
      std::make_unique<TextDiagnosticPrinter>(llvm::errs(), *DiagOpts, false);

  DiagnosticOptions CreateInvocationDiagOpts;
  DiagnosticsEngine CreateInvocationDiags(DiagnosticIDs::create(),
                                          CreateInvocationDiagOpts);
  CreateInvocationDiags.setClient(DiagsConsumer.get(),
                                  /*ShouldOwnClient=*/false);

  auto Invocation = std::make_shared<CompilerInvocation>();
  if (!CompilerInvocation::CreateFromArgs(*Invocation, InputArgs,
                                          CreateInvocationDiags, Exec))
    return 1;

  auto Root = scanAndUpdateCC1InlineWithTool(Tool, *DiagsConsumer,
                                             /*VerboseOS*/ nullptr, *Invocation,
                                             WorkingDirectory);
  if (!Root) {
    Diag.Report(diag::err_cas_depscan_failed) << Root.takeError();
    return 1;
  }
  RootID = Root->toString();

  OutputArgs.resize(1);
  OutputArgs[0] = "-cc1";
  Invocation->generateCC1CommandLine(OutputArgs, SaveArg);

  return DiagsConsumer->getNumErrors() != 0;
}

//===----------------------------------------------------------------------===//
// Mode dispatch
//===----------------------------------------------------------------------===//

static int scanAndUpdateCC1(const char *Exec, ArrayRef<const char *> OldArgs,
                            SmallVectorImpl<const char *> &NewArgs,
                            llvm::vfs::FileSystem &VFS, DiagnosticsEngine &Diag,
                            const llvm::opt::ArgList &Args,
                            const CASOptions &CASOpts, std::string &RootID) {
  llvm::ScopedDurationTimer ScopedTime([&Diag](double Seconds) {
    Diag.Report(diag::remark_compile_job_cache_timing_depscan)
        << llvm::format("%.6fs", Seconds);
  });

  StringRef WorkingDirectory;
  std::string WorkingDirectoryBuf;
  if (auto *Arg = Args.getLastArg(clang::options::OPT_working_directory)) {
    WorkingDirectory = Arg->getValue();
  } else {
    auto CWD = VFS.getCurrentWorkingDirectory();
    if (Error E = llvm::errorCodeToError(CWD.getError())) {
      Diag.Report(diag::err_cas_depscan_failed) << std::move(E);
      return 1;
    }
    WorkingDirectoryBuf = std::move(*CWD);
    WorkingDirectory = WorkingDirectoryBuf;
  }

  StringRef Mode = "auto";
  if (Arg *A = Args.getLastArg(clang::options::OPT_fdepscan_EQ)) {
    Mode = A->getValue();
    // Note: -cc1depscan does not accept '-fdepscan=off' (that means "don't
    // scan", i.e. don't invoke this tool at all).
    if (Mode == "daemon") {
      // Scan-daemon mode (Stage 4 of the upstreaming plan) is not ported in
      // this tree -- see the file header comment. Reject cleanly rather
      // than silently falling back to the inline path, which would be a
      // silent behavior change from what the caller asked for.
      Diag.Report(diag::err_cas_depscan_failed) << llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "-fdepscan=daemon is not supported in this build "
          "(scan-daemon mode has not been ported)");
      return 1;
    }
    if (Mode != "inline" && Mode != "auto") {
      Diag.Report(diag::err_drv_invalid_argument_to_option)
          << Mode << A->getOption().getName();
      return 1;
    }
  }

  auto SaveArg = [&Args](const Twine &T) { return Args.MakeArgString(T); };

  // Note: no daemon-sharing args to collect here (DepscanSharing and its
  // -fdepscan-share*/-fdepscan-daemon= options are Stage 4 material and
  // aren't defined in Options.td in this tree), so "auto" and "inline" are
  // equivalent in this build: both always run the inline, in-process scan.
  return scanAndUpdateCC1Inline(Exec, OldArgs, WorkingDirectory, NewArgs,
                                SaveArg, CASOpts, Diag, RootID);
}

//===----------------------------------------------------------------------===//
// Response-file emission
//===----------------------------------------------------------------------===//

// FIXME: This is a copy of Command::writeResponseFile. Command is too deeply
// tied with clang::Driver to use directly.
static void writeResponseFile(raw_ostream &OS,
                              SmallVectorImpl<const char *> &Arguments) {
  for (const auto *Arg : Arguments) {
    OS << '"';

    for (; *Arg != '\0'; Arg++) {
      if (*Arg == '\"' || *Arg == '\\') {
        OS << '\\';
      }
      OS << *Arg;
    }

    OS << "\" ";
  }
  OS << "\n";
}

int cc1depscan_main(ArrayRef<const char *> Argv, const char *Argv0,
                    void *MainAddr) {
  ensureSufficientStack();

  std::unique_ptr<DiagnosticOptions> DiagOpts;
  {
    auto FoundCC1Args =
        std::find_if(Argv.begin(), Argv.end(), [](const char *Arg) -> bool {
          return (StringRef(Arg) == "-cc1-args");
        });
    if (FoundCC1Args != Argv.end()) {
      SmallVector<const char *, 8> WarnOpts{Argv0};
      WarnOpts.append(FoundCC1Args + 1, Argv.end());
      DiagOpts = CreateAndPopulateDiagOpts(WarnOpts);
    } else {
      DiagOpts = std::make_unique<DiagnosticOptions>();
    }
  }
  auto DiagsConsumer =
      std::make_unique<TextDiagnosticPrinter>(llvm::errs(), *DiagOpts, false);
  DiagnosticsEngine Diags(DiagnosticIDs::create(), *DiagOpts);
  Diags.setClient(DiagsConsumer.get(), /*ShouldOwnClient=*/false);
  auto VFS = [] {
    auto BypassSandbox = llvm::sys::sandbox::scopedDisable();
    return llvm::vfs::getRealFileSystem();
  }();
  ProcessWarningOptions(Diags, *DiagOpts, *VFS);
  if (Diags.hasErrorOccurred())
    return 1;

  // FIXME: Create a new OptionFlag group for cc1depscan.
  const OptTable &Opts = getDriverOptTable();
  unsigned MissingArgIndex, MissingArgCount;
  auto Args = Opts.ParseArgs(Argv, MissingArgIndex, MissingArgCount);
  if (MissingArgCount) {
    Diags.Report(diag::err_drv_missing_argument)
        << Args.getArgString(MissingArgIndex) << MissingArgCount;
    return 1;
  }

  auto *CC1Args = Args.getLastArg(clang::options::OPT_cc1_args);
  if (!CC1Args) {
    llvm::errs() << "missing -cc1-args option\n";
    return 1;
  }

  auto *OutputArg = Args.getLastArg(clang::options::OPT_o);
  std::string OutputPath = OutputArg ? OutputArg->getValue() : "-";

  std::optional<StringRef> DumpDepscanTree;
  if (auto *Arg = Args.getLastArg(clang::options::OPT_dump_depscan_tree_EQ))
    DumpDepscanTree = Arg->getValue();

  SmallVector<const char *> NewArgs;
  std::string RootID;

  CASOptions CASOpts;
  auto ParsedCC1Args =
      Opts.ParseArgs(CC1Args->getValues(), MissingArgIndex, MissingArgCount);
  CompilerInvocation::ParseCASArgs(CASOpts, ParsedCC1Args, Diags);
  CASOpts.ensurePersistentCAS();

  if (int Ret = scanAndUpdateCC1(Argv0, CC1Args->getValues(), NewArgs, *VFS,
                                 Diags, Args, CASOpts, RootID))
    return Ret;

  // FIXME: Use OutputBackend to OnDisk only now.
  auto OutputBackend =
      llvm::makeIntrusiveRefCnt<llvm::vfs::OnDiskOutputBackend>();
  auto OutputFile = consumeDiscardOnDestroy(
      OutputBackend->createFile(OutputPath, llvm::vfs::OutputConfig()
                                                .setTextWithCRLF(true)
                                                .setDiscardOnSignal(false)
                                                .setAtomicWrite(false)));
  if (!OutputFile) {
    Diags.Report(diag::err_fe_unable_to_open_output)
        << OutputPath << llvm::toString(OutputFile.takeError());
    return 1;
  }

  if (DumpDepscanTree) {
    std::error_code EC;
    llvm::raw_fd_ostream RootOS(*DumpDepscanTree, EC);
    if (EC)
      Diags.Report(diag::err_fe_unable_to_open_output)
          << *DumpDepscanTree << EC.message();
    RootOS << RootID << "\n";
  }
  writeResponseFile(*OutputFile, NewArgs);

  if (auto Err = OutputFile->keep()) {
    llvm::errs() << "failed closing outputfile: "
                 << llvm::toString(std::move(Err)) << "\n";
    return 1;
  }
  return 0;
}
