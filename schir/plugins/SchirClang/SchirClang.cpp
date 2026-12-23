// Copyright Jason Rice 2025

#include <schir/Builtins.h>
#include <schir/Context.h>
#include <schir/SchirClang.h>
#include <schir/SchirScheme.h>
#include <schir/Value.h>
#include <clang/AST/Expr.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/FileManager.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendAction.h>
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <clang/Lex/Pragma.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Parse/Parser.h>
#include <clang/Sema/Lookup.h>
#include <clang/Sema/Sema.h>
#include <functional>
#include <ranges>
#include <utility>

#include "LexerWriter.h"
#include "ClangUtil.h"
#include "TemplateProbe.h"

// Manually mangling to support module lookup.
#define SCHIR_CLANG_LIB_STR "_SCHIRL5SschirL5Sclang"

namespace schir {
// The stuff we need to stay alive.
struct SchirClangImpl {
  clang::Parser& ClangParser;
  schir::SchirScheme SchirScheme;
  // Spellings of tokens written to the lexer.
  llvm::BumpPtrAllocator LexerSpellings;
  schir_clang::LexerWriter LexerWriter;
  bool IsResuming = false;
  std::function<void(schir::SourceLocation Loc, llvm::StringRef Str)>
  LexerWriterFn;

  SchirClangImpl(clang::Parser& P)
    : ClangParser(P),
      SchirScheme(),
      LexerSpellings(),
      LexerWriter(P, LexerSpellings)
  { }
  SchirClangImpl(SchirClangImpl const&) = delete;
};
} // namespace schir

namespace {
using schir::ContextLocal;
using schir_clang::DiagReport;
using schir_clang::LexerWriter;
using schir_clang::ParseExpression;
using schir_clang::ParseTypeName;
using schir_clang::RunTemplateProbe;
using schir_clang::getSourceLocation;
using schir::SchirClangImpl;

ContextLocal diag_error;
ContextLocal diag_warning;
ContextLocal diag_note;
ContextLocal hello_world;
ContextLocal write_lexer;
ContextLocal lexer_writer;
ContextLocal expr_eval;
ContextLocal expr_type;
ContextLocal parse_type;
ContextLocal template_probe;
ContextLocal flush_tokens;
ContextLocal namespace_prefix;
ContextLocal is_translation_unit_scope;
ContextLocal current_schir_clang;

void LoadModule(schir::Context& Context) {
  schir::initModuleNames(Context, SCHIR_CLANG_LIB_STR, {
    {"diag-error", ::diag_error.get(Context)},
    {"diag-warning", ::diag_warning.get(Context)},
    {"diag-note", ::diag_note.get(Context)},
    {"hello-world", ::hello_world.get(Context)},
    {"write-lexer", ::write_lexer.get(Context)},
    {"lexer-writer", ::lexer_writer.get(Context)},
    {"expr-eval", ::expr_eval.get(Context)},
    {"expr->type", ::expr_type.get(Context)},
    {"parse-type", ::parse_type.get(Context)},
    {"template-probe", ::template_probe.get(Context)},
    {"flush-tokens", ::flush_tokens.get(Context)},
    {"current-schir-clang", ::current_schir_clang.get(Context)},
    {"namespace-prefix", ::namespace_prefix.get(Context)},
    {"translation-unit-scope?", ::is_translation_unit_scope.get(Context)}
  });
}

static std::unique_ptr<schir::SchirClangImpl> ImplInstance;

// Store the directory given by the prebuilt-module-path plugin argument.
static std::string PrebuiltModulePath;

// Parse the arguments given with -fplugin-arg-SchirClang-<arg>.
class SchirClangArgsAction : public clang::PluginASTAction {
  // Return false to add no AST consumer.
  bool ParseArgs(clang::CompilerInstance const& CI,
                 std::vector<std::string> const& Args) override {
    for (llvm::StringRef Arg : Args) {
      llvm::StringRef Path = Arg;
      if (Path.consume_front("prebuilt-module-path=") && !Path.empty()) {
        PrebuiltModulePath = Path.str();
        continue;
      }
      clang::DiagnosticsEngine& Diags = CI.getDiagnostics();
      unsigned DiagId = Diags.getCustomDiagID(
          clang::DiagnosticsEngine::Error,
          "invalid argument for plugin SchirClang: '%0'");
      Diags.Report(DiagId) << Arg;
    }
    return false;
  }

  std::unique_ptr<clang::ASTConsumer>
  CreateASTConsumer(clang::CompilerInstance&, llvm::StringRef) override {
    return nullptr;
  }

  ActionType getActionType() override { return AddBeforeMainAction; }
};

class SchirSchemePragmaHandler : public clang::ParserPragmaHandler {

public:
  SchirSchemePragmaHandler()
    : ParserPragmaHandler("schir_scheme")
  { }

  void CreateInst(clang::Parser& P, std::unique_ptr<SchirClangImpl>& Inst) {
    // All of the references we capture here should be stable
    // for the lifetime of the compiler.
    Inst = std::make_unique<SchirClangImpl>(P);
    auto& [_, SchirScheme,
           LexerSpellings, TheLexerWriter,
           IsResuming, LexerWriterFn] = *Inst;
    schir::SchirScheme& HS = SchirScheme;

    // Capture Inst pointer (by value) to construct SchirClang in lambda procs.
    SchirClangImpl* InstPtr = Inst.get();

    // Report an error object and its notes as diagnostics.
    auto ErrorHandler = [&](schir::Context& C,
                            schir::ValueRefs Args) {
      if (Args.size() != 1)
        return C.RaiseError("invalid arity");
      schir::Error* Error = dyn_cast<schir::Error>(Args.front());
      schir::FullSourceLocation EmbeddedLoc;
      llvm::StringRef ErrMsg;
      if (Error) {
        ErrMsg = Error->getMessage().getStringRef();
        EmbeddedLoc = C.getFullSourceLocation(Error);
      }
      else {
        ErrMsg = C.CreateFormatted(
            "uncaught exception of non-error type: {}", Args.front())
          ->getStringRef();
        EmbeddedLoc = C.getFullSourceLocation();
      }

      auto& Diags = P.getPreprocessor().getDiagnostics();
      DiagReport<clang::DiagnosticsEngine::Level::Error>{}(
            SchirScheme, EmbeddedLoc, Diags, ErrMsg);
      if (Error)
        for (schir::Value Irr : Error->getIrritants()) {
          if (auto* Note = dyn_cast<schir::Error>(Irr)) {
            llvm::StringRef NoteMsg = Note->getMessage().getStringRef();
            schir::FullSourceLocation EmLoc = C.getFullSourceLocation(Note);
            DiagReport<clang::DiagnosticsEngine::Level::Note>{}(
                  SchirScheme, EmLoc, Diags, NoteMsg);
          }
        }
      C.Cont();
    };
    SchirScheme.RegisterErrorHandler(ErrorHandler);

    // Load the static builtin module.
    auto diag_gen = [&](auto DiagReportFn) {
      return [&, DiagReportFn](schir::Context& C, schir::ValueRefs Args) {
        if (Args.size() < 1 || Args.size() > 2) {
          C.RaiseError("invalid arity to function", C.getCallee());
          return;
        }

        if (!schir::isa<schir::String, schir::Symbol>(Args[0])) {
          C.RaiseError("expecting string or identifier", C.getCallee());
          return;
        }

        llvm::StringRef Err = Args[0].getStringRef();
        schir::SourceLocation Loc;
        if (Args.size() > 1)
          Loc = Args[1].getSourceLocation();

        auto& Diags = P.getPreprocessor().getDiagnostics();
        DiagReportFn(HS, Loc, Diags, Err);
        C.Cont();
      };
    };

    auto diag_error = diag_gen(
        DiagReport<clang::DiagnosticsEngine::Level::Error>{});
    auto diag_warning = diag_gen(
        DiagReport<clang::DiagnosticsEngine::Level::Warning>{});
    auto diag_note = diag_gen(
        DiagReport<clang::DiagnosticsEngine::Level::Note>{});

    auto hello_world = [](schir::Context& C, schir::ValueRefs Args) {
      llvm::errs() << "hello world (from clang)\n";
      C.Cont();
    };

    auto expr_eval = [InstPtr](schir::Context& C,
                                  schir::ValueRefs Args) mutable {
      schir::SourceLocation Loc;
      schir::Value Input;
      if (Args.size() == 2) {
        // Accept any value that may have a source location.
        Loc = Args[0].getSourceLocation();
        Input = Args[1];
      } else if (Args.size() == 1) {
        Input = Args[0];
      } else {
        return C.RaiseError("invalid arity");
      }
      if (!schir::isa<schir::String, schir::Symbol>(Input)) {
        C.RaiseError("expecting string or identifier", C.getCallee());
        return;
      }
      llvm::StringRef Source = Input.getStringRef();
      if (!Loc.isValid())
        Loc = Input.getSourceLocation();
      if (!Loc.isValid())
        Loc = C.getLoc();

      schir::SchirClang SchirClang(InstPtr);
      schir::Value Result = SchirClang.ExprEval(Loc, Source);
      if (SchirClang.HasError())
        C.RaiseError(SchirClang.ErrorMsg);
      else
        C.Cont(Result);
    };

    auto expr_type = [InstPtr](schir::Context& C,
                                  schir::ValueRefs Args) mutable {
      if (Args.size() != 1)
        return C.RaiseError("invalid arity");

      schir::Value Arg = Args.front();
      llvm::StringRef ExprStr = Arg.getStringRef();
      if (ExprStr.empty())
        return C.RaiseError("expecting nonempty string-like", Arg);

      schir::SourceLocation Loc = Arg.getSourceLocation();
      if (!Loc.isValid())
        Loc = C.getLoc();

      schir::SchirClang SchirClang(InstPtr);
      std::string ResultStr = SchirClang.ExprType(Loc, ExprStr);

      if (SchirClang.HasError())
        return C.RaiseError(SchirClang.ErrorMsg);

      schir::Value Result = C.CreateSymbol(ResultStr);
      C.Cont(Result);
    };

    // Parse a typename in the current context and return a namespace
    // qualified typename (as a string-like.)
    auto parse_type = [InstPtr](schir::Context& C,
                                   schir::ValueRefs Args) mutable {
      if (Args.size() != 1)
        return C.RaiseError("invalid arity");

      schir::Value Arg = Args.front();
      llvm::StringRef TypeStr = Arg.getStringRef();
      if (TypeStr.empty())
        return C.RaiseError("expecting nonempty string-like", Arg);

      schir::SourceLocation Loc = Arg.getSourceLocation();
      if (!Loc.isValid())
        Loc = C.getLoc();

      schir::SchirClang SchirClang(InstPtr);
      std::string ResultStr = SchirClang.ParseType(Loc, TypeStr);

      if (SchirClang.HasError())
        return C.RaiseError(SchirClang.ErrorMsg);

      schir::Value Result = C.CreateSymbol(ResultStr);
      C.Cont(Result);
    };

    // (template-probe loc "my::foo"
    //  """
    //    nbdl::match(std::declval<SomeType>(), [](auto const& arg) {
    //      my::foo<std::remove_cvref_t<decltype(arg)>>{};
    //    });
    //  """)
    auto template_probe = [InstPtr](schir::Context& C,
                                    schir::ValueRefs Args) mutable {
      if (Args.size() != 3)
        return C.RaiseError("invalid arity");
      schir::SourceLocation Loc = Args[0].getSourceLocation();
      llvm::StringRef TemplateName = Args[1].getStringRef();
      llvm::StringRef Expr = Args[2].getStringRef();
      if (TemplateName.empty())
        return C.RaiseError("expecting non empty string-like", Args[1]);
      if (Expr.empty())
        return C.RaiseError("expecting non empty string-like", Args[2]);

      schir::SchirClang SchirClang(InstPtr);
      llvm::SmallVector<std::vector<std::string>, 8> Templates;
      SchirClang.TemplateProbe(Templates, Loc, TemplateName, Expr);

      if (SchirClang.HasError())
        return C.RaiseError(SchirClang.ErrorMsg);

      // Return List of Lists
      schir::Value LOL = schir::Empty();
      for (auto& TypeStrs : Templates | std::views::reverse) {
        schir::Value List = schir::Empty();
        for (auto& TypeStr : TypeStrs | std::views::reverse)
          List = C.CreatePair(C.CreateSymbol(TypeStr), List);
        LOL = C.CreatePair(List, LOL);
      }
      C.Cont(LOL);
    };

    // Prefix an optionally provided string-like name with
    // the fully qualified namespace.
    // Return result as a string.
    auto namespace_prefix = [&P](schir::Context& C, schir::ValueRefs Args) {
      if (Args.size() > 1)
        return C.RaiseError("invalid arity");

      llvm::StringRef Name;
      if (Args.size() == 1) {
        if (!schir::isa<schir::String, schir::Symbol>(Args[0]))
          return C.RaiseError("expecting string or identifier", Args[0]);
        Name = Args[0].getStringRef();
      }

      // Walk up the enclosing DeclContexts collecting namespace
      // names ignoring anonymous namespaces.
      llvm::SmallVector<llvm::StringRef, 4> Names;
      if (!Name.empty())
        Names.push_back(Name);
      for (clang::DeclContext* DC = P.getActions().CurContext;
           DC; DC = DC->getParent()) {
        if (auto* NS = clang::dyn_cast<clang::NamespaceDecl>(DC))
          if (!NS->isAnonymousNamespace())
            Names.push_back(NS->getName());
      }

      llvm::SmallString<64> Prefix;
      for (llvm::StringRef N : llvm::reverse(Names)) {
        Prefix += "::";
        Prefix += N;
      }
      if (Prefix.empty())
        Prefix += "::";

      C.Cont(schir::Value(C.CreateString(Prefix)));
    };

    // Return true if the pragma is at translation unit scope.
    auto is_translation_unit_scope = [&P](schir::Context& C,
                                          schir::ValueRefs Args) {
      if (!Args.empty())
        return C.RaiseError("invalid arity");
      C.Cont(schir::Bool(P.getActions().CurContext->isTranslationUnit()));
    };

    // Find a file with Clang's header search.
    auto LookupFile = [&P](clang::SourceLocation Loc,
                           llvm::StringRef Filename) {
      return P.getPreprocessor().LookupFile(
          Loc, Filename, false, nullptr, nullptr, nullptr, nullptr, nullptr,
          nullptr, nullptr, nullptr);
    };

    // This is a special system specific function so we can
    // use Clang's file search and source locations.
    auto ParseSourceFileFn = [&P, &HS, LookupFile](schir::Context& C,
                                    schir::SourceLocation Loc,
                                    schir::String* RequestedFilename) {
      clang::Preprocessor& PP = P.getPreprocessor();
      schir::FullSourceLocation
        FullLoc = HS.getFullSourceLocation(Loc);
      clang::SourceLocation ClangLoc = getSourceLocation(FullLoc);
      clang::OptionalFileEntryRef File
        = LookupFile(ClangLoc, RequestedFilename->getView());
      if (!File) {
        schir::String* ErrMsg = C.CreateString("error opening file: ",
                                            RequestedFilename->getStringRef());
        return C.RaiseError(ErrMsg, schir::Value(RequestedFilename));
      }
      // Determine if file is a system file... as if!
      clang::SrcMgr::CharacteristicKind FileChar =
        PP.getHeaderSearchInfo()
          .getFileDirFlavor(*File);
      clang::FileID FileId =
        PP.getSourceManager().createFileID(*File, ClangLoc, FileChar);
      clang::SourceLocation StartLoc =
        PP.getSourceManager().getLocForStartOfFile(FileId);
      std::optional<llvm::MemoryBufferRef> Buffer =
        PP.getSourceManager().getBufferOrNone(FileId, ClangLoc);
      if (!Buffer)
        return C.RaiseError("error opening file buffer",
                            schir::Value(RequestedFilename));
      llvm::SmallString<128> Path(File->getName());
      PP.getFileManager().makeAbsolutePath(Path);
      // Is it over yet?
      HS.ParseSourceFile(StartLoc.getRawEncoding(),
                         Path,
                         Buffer->getBufferStart(),
                         Buffer->getBufferEnd(),
                         Buffer->getBufferStart());
    };

    schir::Context& Context = SchirScheme.getContext();
    schir::builtins::InitParseSourceFile(Context, ParseSourceFileFn);
    Context.LookupIncludeFileFn = [&P, &HS, LookupFile](
                                      llvm::StringRef Filename) {
      clang::SourceLocation Loc = getSourceLocation(
          HS.getFullSourceLocation(HS.getContext().getLoc()));
      clang::OptionalFileEntryRef File = LookupFile(Loc, Filename);
      if (!File)
        return std::string();
      llvm::SmallString<128> Path(File->getName());
      P.getPreprocessor().getFileManager().makeAbsolutePath(Path);
      return std::string(Path);
    };
    Context.OpenSourceFileFn = [&P, &HS](llvm::StringRef Path) {
      clang::SourceManager& SM = P.getPreprocessor().getSourceManager();
      clang::OptionalFileEntryRef File
        = SM.getFileManager().getOptionalFileRef(Path);
      if (!File)
        return schir::SourceFile();
      clang::FileID FileId
        = SM.getOrCreateFileID(*File, clang::SrcMgr::C_User);
      std::optional<llvm::MemoryBufferRef> Buffer
        = SM.getBufferOrNone(FileId);
      if (!Buffer)
        return schir::SourceFile();
      return HS.getExternalFile(
          SM.getLocForStartOfFile(FileId).getRawEncoding(), Path,
          Buffer->getBuffer());
    };
    if (!PrebuiltModulePath.empty()) {
      llvm::SmallString<128> Path(PrebuiltModulePath);
      P.getPreprocessor().getFileManager().makeAbsolutePath(Path);
      SchirScheme.SetPrebuiltModulePath(Path, /*IsWritable=*/true);
    }
    ::current_schir_clang.set(Context,
        Context.CreateAny<schir::SchirClangImpl*>(InstPtr));
    ::diag_error.set(Context, Context.CreateLambda(diag_error));
    ::diag_warning.set(Context, Context.CreateLambda(diag_warning));
    ::diag_note.set(Context, Context.CreateLambda(diag_note));
    ::hello_world.set(Context, Context.CreateLambda(hello_world));
    ::expr_eval.set(Context, Context.CreateLambda(expr_eval));
    ::expr_type.set(Context, Context.CreateLambda(expr_type));
    ::parse_type.set(Context, Context.CreateLambda(parse_type));
    ::template_probe.set(Context, Context.CreateLambda(template_probe));
    ::namespace_prefix.set(Context, Context.CreateLambda(namespace_prefix));
    ::is_translation_unit_scope.set(Context,
        Context.CreateLambda(is_translation_unit_scope));
    // (write-lexer Loc StrN ...)
    ::write_lexer.set(Context,
        Context.CreateLambda([InstPtr](schir::Context& C,
                                 schir::ValueRefs Args) mutable {
      schir::SourceLocation Loc;
      schir::Value Output;
      if (Args.size() == 0)
        return C.RaiseError("invalid arity");
      if (Args.size() > 1) {
        // Accept any value that may have a source location.
        Loc = Args[0].getSourceLocation();
        Args = Args.drop_front();
      }
      llvm::SmallString<128> BufStr;
      for (schir::Value Output : Args) {
        if (!schir::isa<schir::String, schir::Symbol>(Output))
          return C.RaiseError(C.CreateString(
                "invalid type: ",
                schir::getKindName(Output.getKind()),
                ", expecting string or identifier"
                ), Output);
        BufStr.append(Output.getStringRef());

        // Try to get a valid source location.
        if (!Loc.isValid()) Loc = Output.getSourceLocation();
        if (!Loc.isValid()) Loc = C.getLoc();
      }

      schir::SchirClang SchirClang(InstPtr);
      llvm::StringRef Result(BufStr);
      SchirClang.WriteLexer(Loc, Result);
      C.Cont();
    }));

    // Also provide a type erased LexerWriterFnRef which is
    // more suited to calling in c++.
    LexerWriterFn = [InstPtr](schir::SourceLocation Loc,
                                 llvm::StringRef Str) mutable {
      schir::SchirClang SchirClang(InstPtr);
      SchirClang.WriteLexer(Loc, Str);
    };
    auto LWF = schir::LexerWriterFnRef(LexerWriterFn);
    ::lexer_writer.set(Context, Context.CreateAny(LWF));

    // Create scheme proc to allow the user to
    // flush tokens and continue evaluation.
    // Note that we merely break where flush is called
    // after evaluation is complete.
    auto FlushTokens = [InstPtr, this](schir::Context& C, schir::ValueRefs) {
      auto& HS = InstPtr->SchirScheme;
      auto& LexerWriter = InstPtr->LexerWriter;
      bool& IsResuming = InstPtr->IsResuming;

      if (LexerWriter.empty())
        return C.Cont();
      IsResuming = true;
      schir::FullSourceLocation HSLoc = HS.getFullSourceLocation(C.getLoc());
      clang::SourceLocation Loc = getSourceLocation(HSLoc);
      LexerWriter.PushResumeToken(Loc, this);
      HS.Break();
    };
    ::flush_tokens
      .set(Context, Context.CreateLambda(FlushTokens));
    SchirScheme.RegisterModule(SCHIR_CLANG_LIB_STR, LoadModule);
  }

  void HandleParseExternalDeclaration(
                    clang::Parser& P,
                    clang::Token& Tok,
                    clang::DeclGroupRef&) override {
    // Only supporting one instance at a time.
    if (!ImplInstance)
      CreateInst(P, ImplInstance);
    assert(&ImplInstance->ClangParser == &P);
    auto& [_, SchirScheme,
           _, TheLexerWriter,
           IsResuming, _] = *ImplInstance;
    clang::Preprocessor& PP = P.getPreprocessor();

    schir::Context& Context = SchirScheme.getContext();

    // Do the thing or the other thing.
    if (!IsResuming) {
      schir::Lexer SchemeLexer;
      auto LexerInitFn = [&](clang::SourceLocation Loc,
                             llvm::StringRef Name,
                             char const* BufferStart,
                             char const* BufferEnd,
                             char const* BufferPtr) {
        SchemeLexer = SchirScheme.createEmbeddedLexer(
                            Loc.getRawEncoding(), Name,
                            BufferStart, BufferEnd, BufferPtr);
      };
      PP.InitEmbeddedLexer(LexerInitFn);
      schir::TokenKind Terminator = schir::tok::r_brace;
      SchirScheme.ParseTopLevelCommands(SchemeLexer, Terminator);
      PP.FinishEmbeddedLexer(SchemeLexer.GetByteOffset());
      SchirScheme.ProcessPendingExprs(schir::builtins::eval);
    } else {
      IsResuming = false;
      SchirScheme.Resume();
    }

    TheLexerWriter.FlushTokens();
    // If its not eod there was some issue with the pragma syntax.
    if (P.getCurToken().is(clang::tok::eod))
      P.ConsumeToken();
  }
};

} // namespace

static clang::PragmaHandlerRegistry::Add<SchirSchemePragmaHandler>
PragmaHandler("schir_scheme", "embed compile-time scheme");

static clang::FrontendPluginRegistry::Add<SchirClangArgsAction>
ArgsAction("SchirClang", "parse the arguments of the SchirClang plugin");

// Give the PassPlugin stuff access to needed stuff.
namespace schir_clang {
schir::SchirScheme* getSchirSchemeInstance() {
  if (ImplInstance)
    return &ImplInstance->SchirScheme;
  return nullptr;
}
} // namespace schir_clang

namespace schir {
void SchirClang::TemplateProbe(
              llvm::SmallVectorImpl<std::vector<std::string>>& Results,
              schir::SourceLocation Loc,
              llvm::StringRef TemplateName,
              llvm::StringRef Expr) {
  auto& [Parser, SchirScheme, LexerSpellings,
         _, _, _] = getImpl();
  RunTemplateProbe(Results, ErrorMsg, Parser, SchirScheme,
                   LexerSpellings, Loc, TemplateName, Expr);
}

schir::Value SchirClang::ExprEval(schir::SourceLocation Loc,
                                  llvm::StringRef ExprStr) {
  auto& [Parser, SchirScheme, LexerSpellings,
         _, _, _] = getImpl();
  clang::ExprResult ExprResult = ParseExpression(Parser, SchirScheme,
                                                 LexerSpellings,
                                                 Loc, ExprStr);

  // Process the parsing result if any.
  if (ExprResult.isInvalid()) {
    SetError("clang expression parsing failed");
    return nullptr;
  }
  clang::Expr* Expr = ExprResult.get();

  if (Expr->isValueDependent()) {
    SetError("cannot evaluate dependent expression");
    return nullptr;
  }

  // Handle std::array<char, N> as schir::String.
  if (std::optional<uint64_t> N =
        schir_clang::GetStdArrayCharSize(Expr->getType()))
    return schir_clang::EvalArrayCharExpr(Parser, SchirScheme, ErrorMsg,
                                          Expr, *N);

  // Handle std::string_view as schir::String.
  if (schir_clang::IsStdStringView(Expr->getType()))
    return schir_clang::EvalStringViewExpr(Parser, SchirScheme,
                                           LexerSpellings, ErrorMsg,
                                           Loc, ExprStr);

  if (Expr->getType()->isRecordType()) {
    SetError("expr-eval expects a std::array<char, N> or "
             "std::string_view for a string-like result");
    return nullptr;
  }

  // ConstantExpr eval.
  clang::Expr::EvalResult EvalResult;
  if (!Expr->EvaluateAsRValue(EvalResult,
        Parser.getActions().getASTContext())) {
    // The evaluation failed.
    // TODO Have Clang emit the diagnostics (ie From EvalResult.Diag)
    SetError("clang expression evaluation failed");
    return nullptr;
  }

  // Convert EvalResult/APValue to Scheme value.
  schir::Value Result;
  using APValue = clang::APValue;
  switch (EvalResult.Val.getKind()) {
    case APValue::None:
    case APValue::Indeterminate: {
      // ... Or maybe we allow errors. (ie like SFINAE)
      Result = schir::Undefined();
      SetError("clang expression evaluation failed");
      return nullptr;
    }
    case APValue::Int: {
      llvm::APSInt Int = EvalResult.Val.getInt();
      if (Expr->getType()->isBooleanType()) {
        Result = schir::Bool(Int.getBoolValue());
      } else if (Int.isSignedIntN(32)) {
        Result = schir::Int(Int.getZExtValue());
      }
      break;
    }
    // TODO Support these value types.
    case APValue::Float:
    case APValue::FixedPoint:
    case APValue::ComplexInt:
    case APValue::ComplexFloat:
    case APValue::Vector:
    case APValue::Array:
    case APValue::Struct:

    // Will not support.
    case APValue::LValue:
    case APValue::Union:
    case APValue::MemberPointer:
    case APValue::AddrLabelDiff:
      // Do nothing.
    break;
  }

  return Result;
}

bool SchirClang::ExprEvalBool(schir::SourceLocation Loc,
                              llvm::StringRef ExprStr) {
  schir::Value V = ExprEval(Loc, ExprStr);
  if (HasError())
    return false;
  if (!schir::isa_and_nonnull<schir::Bool>(V)) {
    SetError("expecting boolean result");
    return false;
  }
  return static_cast<bool>(schir::cast<schir::Bool>(V));
}

std::string SchirClang::ExprType(schir::SourceLocation Loc,
                                 llvm::StringRef ExprStr) {
  auto& [Parser, SchirScheme, LexerSpellings,
         _, _, _] = getImpl();
  clang::ExprResult ExprResult = ParseExpression(Parser, SchirScheme,
                                                 LexerSpellings,
                                                 Loc, ExprStr);
  // Process the parsing result if any.
  if (ExprResult.isInvalid()) {
    SetError("clang expression parsing failed");
    return {};
  }

  clang::Expr* Expr = ExprResult.get();

  if (Expr->isValueDependent()) {
    SetError("expression has dependent type");
    return {};
  }

  clang::QualType QT = Expr->getType();
  if (QT.isNull()) {
    SetError("clang expression type failed");
    return {};
  }

  return schir_clang::TypeToString(Parser.getActions().getASTContext(), QT);
}

std::string SchirClang::ParseType(schir::SourceLocation Loc,
                                  llvm::StringRef TypeStr,
                                  CVRefQualifiers* Quals) {
  auto& [Parser, SchirScheme, LexerSpellings,
         _, _, _] = getImpl();
  clang::TypeResult TypeResult = ParseTypeName(Parser, SchirScheme,
                                               LexerSpellings,
                                               Loc, TypeStr);
  if (TypeResult.isInvalid()) {
    SetError("clang type parsing failed");
    return {};
  }

  clang::QualType QT = clang::Sema::GetTypeFromParser(TypeResult.get());
  if (QT.isNull()) {
    SetError("clang expression type failed");
    return {};
  }

  if (Quals) {
    clang::QualType NonRefQT = QT.getCanonicalType().getNonReferenceType();
    Quals->IsConst = NonRefQT.isConstQualified();
    Quals->IsVolatile = NonRefQT.isVolatileQualified();
    Quals->IsLValueRef = QT->isLValueReferenceType();
    Quals->IsRValueRef = QT->isRValueReferenceType();
  }
  return schir_clang::TypeToString(Parser.getActions().getASTContext(), QT);
}

void SchirClang::WriteLexer(schir::SourceLocation Loc, llvm::StringRef Str) {
  SchirClangImpl& Inst = getImpl();
  Inst.LexerWriter.Tokenize(getSourceLocation(
        Inst.SchirScheme.getFullSourceLocation(Loc)),
        Str);
}

} // namespace schir
