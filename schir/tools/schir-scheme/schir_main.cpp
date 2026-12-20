//===-- schir_main.cpp - SchirScheme ------------ --------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This is the entry point to the schir scheme interpreter.
//
//===----------------------------------------------------------------------===//

#include <schir/Builtins.h>
#include <schir/Lexer.h>
#include <schir/Parser.h>
#include <schir/SchirScheme.h>
#include <schir/SourceManager.h>
#include <schir/Value.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/IOSandbox.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/InitLLVM.h>
#include <llvm/Support/Process.h>
#include <string>
#include <system_error>

namespace cl = llvm::cl;

enum class ExecutionMode {
  none,
  repl_check,
  read,
  mlir,
};

static cl::opt<std::string> InputFilename(cl::Positional,
                                          cl::desc("<input file>"),
                                          cl::init("-"));

static cl::opt<ExecutionMode> InputMode(
  "mode", cl::desc("mode of execution"),
  cl::values(
    cl::OptionEnumValue{"repl-check",
                        (int)ExecutionMode::repl_check,
                        "evaluate and print each command, continue after "
                        "errors, and exit 1 if any occurred"},
    cl::OptionEnumValue{"read",
                        (int)ExecutionMode::read,
                        "just read and print"},
    cl::OptionEnumValue{"mlir",
                        (int)ExecutionMode::mlir,
                        "verify and output mlir code to stderr"}),
  cl::init(ExecutionMode::none));

static cl::list<std::string> InputIncludePaths(
  "module-path", cl::desc("Specify a path used for file lookup."));

static cl::alias InputModulePathAlias(
  "I", cl::desc("Alias for -module-path"), cl::aliasopt(InputIncludePaths));

static cl::opt<std::string> InputPrebuiltModulePath(
  "prebuilt-module-path",
  cl::desc("Specify the directory of prebuilt module files."),
  cl::init(""));

static cl::opt<bool> InputNoSavePrebuiltModule(
  "no-save-prebuilt-module",
  cl::desc("Do not write prebuilt module files."));

static cl::list<std::string> InputLoadModules(
  "load-module",
  cl::desc("Load every module in a prebuilt module file."));

static void PrintError(llvm::StringRef Label, schir::Context& C,
                       schir::Error* Error) {
  auto SL = C.getFullSourceLocation(Error);
  llvm::StringRef Err = Error->getMessage().getStringRef();
  if (SL.isValid()) {
    schir::SourceLineContext LineContext = SL.getLineContext();
    llvm::errs() << LineContext.FileName
                 << ':' << LineContext.LineNumber
                 << ':' << LineContext.Column << ": "
                 << Label << ": " << Err << '\n'
                 << LineContext.LineRange << '\n';
    // Display the caret pointing to the point of interest.
    for (unsigned i = 1; i < LineContext.Column; i++) {
      llvm::errs() << ' ';
    }
    llvm::errs() << "^\n";
  } else {
    llvm::errs() << Label << ": " << Err << "\n\n";
  }
}

static bool HasErrors = false;

// Print an uncaught exception object with its notes.
static void ReportError(schir::Context& C, schir::Value Obj) {
  HasErrors = true;
  // Keep printed results ordered before the error.
  llvm::outs().flush();
  auto* Error = dyn_cast<schir::Error>(Obj);
  if (Error) {
    PrintError("error", C, Error);
    for (schir::Value Irr : Error->getIrritants()) {
      if (auto* Note = dyn_cast<schir::Error>(Irr))
        PrintError("note", C, Note);
    }
  } else {
    llvm::errs() << "uncaught exception of non-error object:";
    Obj.dump();
    llvm::errs() << "\n\n";
  }
}

// Evaluate a command and write its results unless an error occurs.
static void EvalAndPrint(schir::Context& C, schir::Value Val,
                         schir::Value Env) {
  // Capture the continuation of the command to escape to on error.
  C.CallCC(C.CreateLambda([](schir::Context& C, schir::ValueRefs Args) {
    schir::Value Handler = C.CreateLambda(
      [](schir::Context& C, schir::ValueRefs Args) {
        ReportError(C, Args.front());
        C.Apply(C.getCapture(0), schir::Value(schir::Undefined()));
      }, schir::CaptureList{Args[0]});
    schir::Value Thunk = C.CreateLambda(
      [](schir::Context& C, schir::ValueRefs) {
        C.PushCont([](schir::Context& C, schir::ValueRefs Results) {
          for (schir::Value Result : Results) {
            if (isa<schir::Undefined>(Result))
              continue;
            schir::write(llvm::outs(), Result);
            llvm::outs() << '\n';
          }
          C.Cont();
        });
        schir::eval(C, C.getCapture(0), C.getCapture(1));
      }, schir::CaptureList{C.getCapture(0), C.getCapture(1)});
    C.WithExceptionHandler(Handler, Thunk);
  }, schir::CaptureList{Val, Env}));
}

void ProcessTopLevelExpr(schir::Context& Context, schir::ValueRefs Values) {
  assert(Values.size() == 2 && "expecting 2 arguments");
  schir::Value Val = Values[0];
  schir::Value Env = Values[1];
  switch (InputMode.getValue()) {
  case ExecutionMode::repl_check:
    EvalAndPrint(Context, Val, Env);
    return;
  case ExecutionMode::mlir:
    schir::compile(Context, Val, Env, schir::Undefined());
    return;
  case ExecutionMode::read:
    Val.dump();
    Context.Cont();
    return;
  default:
    schir::eval(Context, Val, Env);
  }
}

void SetIncludePaths(schir::SchirScheme& SchirScheme) {
  schir::Context& C = SchirScheme.getContext();
  llvm::SmallVector<schir::Value, 4> Paths;
  for (std::string const& Str : InputIncludePaths) {
    auto AbsPath = llvm::SmallString<128>(llvm::StringRef(Str));
    llvm::sys::fs::make_absolute(AbsPath);
    Paths.push_back(C.CreateString(AbsPath.str()));
  }
  schir::Value PathList = C.CreateList(Paths);
  SchirScheme.SetIncludePaths(PathList);
}

void SetPrebuiltModulePath(schir::SchirScheme& SchirScheme) {
  llvm::SmallString<128> AbsPath;
  if (!InputPrebuiltModulePath.empty()) {
    AbsPath = InputPrebuiltModulePath;
    llvm::sys::fs::make_absolute(AbsPath);
  }
  SchirScheme.SetPrebuiltModulePath(AbsPath, !InputNoSavePrebuiltModule);
}

int main(int argc, char const** argv) {
  // Disable LLVM IO sandboxing.
  auto SandboxDisableRAII = llvm::sys::sandbox::scopedDisable();
#if 0
  // TODO Provide interactive looping.
  //      Also look at llvm::LineEditor.
  bool IsInteractive = llvm::sys::Process::StandardInIsUserInput();
#endif
  llvm::InitLLVM LLVM_(argc, argv);
  schir::SchirScheme SchirScheme;
  SchirScheme.InitSourceFileStorage();
  cl::ParseCommandLineOptions(argc, argv);

  SetIncludePaths(SchirScheme);
  SetPrebuiltModulePath(SchirScheme);
  for (std::string const& Filename : InputLoadModules) {
    // Report errors through the MLIR diagnostics.
    if (SchirScheme.getContext().LoadModuleFile(Filename))
      std::exit(1);
  }

  // Create error handler.
  SchirScheme.RegisterErrorHandler(
    [](schir::Context& C, schir::ValueRefs Args) {
      ReportError(C, Args.front());
      C.Cont();
    });

  // Run the top level expressions in the file.
  SchirScheme.ProcessTopLevelCommands(InputFilename,
                                      ProcessTopLevelExpr);

  if (InputMode.getValue() == ExecutionMode::mlir) {
    SchirScheme.getContext().verifyModule();
    SchirScheme.getContext().printModuleOp();
  }
  if (HasErrors) std::exit(1);
}
