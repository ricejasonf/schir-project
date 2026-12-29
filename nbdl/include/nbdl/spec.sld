(import (schir base))

(define-library (nbdl spec)
  (import (schir base)
          (schir mlir)
          (schir mlir all-passes)
          (schir llvm pass)
          (schir clang)
          (schir mangle)
          (only (schir builtins)
                load-prebuilt-module
                save-prebuilt-module
                prebuilt-module-writable?)
          (nbdl spec impl))
  (begin
    ;; Note that the %match functions in this implementation
    ;; use a CPS style where callbacks can be called multiple
    ;; times to generate code for the regions of every combination
    ;; of possible branches.

    (load-plugin "libNbdl.so")
    (define translate-cpp
      (load-builtin "nbdl_spec_translate_cpp"))
    (define declare-cpp
      (load-builtin "nbdl_spec_declare_cpp"))
    (define notify-handlers
      (load-builtin "nbdl_spec_notify_handlers"))
    (define external-fns
      (load-builtin "nbdl_spec_external_fns"))
    (define import-library-ops
      (load-builtin "nbdl_spec_import_library_ops"))
    (define create-library-module
      (load-builtin "nbdl_spec_create_library_module"))
    (define struct-ops
      (load-builtin "nbdl_spec_struct_ops"))
    (define struct-init-fns
      (load-builtin "nbdl_spec_struct_init_fns"))
    (define define-llvm-wrapper
      (load-builtin "nbdl_spec_define_llvm_wrapper"))
    (define mark-c-adapter
      (load-builtin "nbdl_spec_mark_c_adapter"))
    (define close-previous-scope
      (load-builtin "nbdl_spec_close_previous_scope"))
    (define register-nbdl-dialect
      (load-builtin "nbdl_spec_register_nbdl_dialect"))
    (define store-value?
      (load-builtin "nbdl_spec_is_store"))
    (define nbdl_spec_create_store_type
      (load-builtin "nbdl_spec_create_store_type"))
    (define nbdl_run_flatten_pass
      (load-builtin "nbdl_run_flatten_pass"))
    (define nbdl_run_inference_passes
      (load-builtin "nbdl_run_inference_passes"))
    (define delayed-def-op?
      (load-builtin "nbdl_spec_has_delayed_def"))
    (define nbdl_spec_raw_variant_type
      (load-builtin "nbdl_spec_raw_variant_type"))
    (define nbdl_spec_variant_holder_type
      (load-builtin "nbdl_spec_variant_holder_type"))
    (define nbdl_spec_type_to_cpp_type
      (load-builtin "nbdl_spec_type_to_cpp_type"))
    (define nbdl_spec_cpp_alias_type
      (load-builtin "nbdl_spec_cpp_alias_type"))
    (define nbdl_spec_qual_cpp_alias_type
      (load-builtin "nbdl_spec_qual_cpp_alias_type"))
    (define nbdl_spec_struct_type
      (load-builtin "nbdl_spec_struct_type"))
    (define nbdl_spec_qual_type
      (load-builtin "nbdl_spec_qual_type"))
    (define nbdl_spec_struct_def_type
      (load-builtin "nbdl_spec_struct_def_type"))
    (define nbdl_spec_struct_self_type
      (load-builtin "nbdl_spec_struct_self_type"))
    (define nbdl_spec_struct_member_types
      (load-builtin "nbdl_spec_struct_member_types"))
    (define verify-recursive-visits
      (load-builtin "nbdl_spec_verify_recursive_visits"))
    (define nbdl_spec_tag_type
      (load-builtin "nbdl_spec_tag_type"))
    (define tag-type?
      (load-builtin "nbdl_spec_is_tag_type"))
    (define struct-type?
      (load-builtin "nbdl_spec_is_struct_type"))
    (define member-name-type
      (load-builtin "nbdl_spec_member_name_type"))
    (define func-name-type
      (load-builtin "nbdl_spec_func_name_type"))
    (define struct-name-type
      (load-builtin "nbdl_spec_struct_name_type"))
    (define member-name?
      (load-builtin "nbdl_spec_is_member_name"))

    ;; Create a !nbdl.qual_cpp_alias type with a C++ typename to
    ;; be canonicalized as !nbdl.qual keeping cvref qualifiers.
    ;; Use this for `define-fn` parameters.
    (define (!cpp Typename)
      (nbdl_spec_qual_cpp_alias_type Typename))

    ;; Create a !nbdl.qual type of an lvalue reference to
    ;; a named-struct or !nbdl.struct type, or cast a value
    ;; to an lvalue reference to its struct.
    (define-syntax &
      (syntax-rules ()
        ((& T) (%qual-cast (syntax-source-loc T) T 'lvalue_ref))))

    ;; Create a !nbdl.qual type of a const lvalue reference to
    ;; a named-struct or !nbdl.struct type, or cast a value
    ;; to a const lvalue reference to its struct.
    (define-syntax const&
      (syntax-rules ()
        ((const& T)
         (%qual-cast (syntax-source-loc T) T 'const 'lvalue_ref))))

    ;; Lift a string-like or named-struct to its type
    ;; or return the mlir type as is.
    ;; Raise errors at the optional source location of T.
    (define (%cpp-or-type T . MaybeLoc)
      (define Loc (if (pair? MaybeLoc) (car MaybeLoc) #f))
      (define Message "expecting a type: {}")
      (cond
        ((or (string? T) (symbol? T)) (nbdl_spec_cpp_alias_type T))
        ((named-struct? T) (named-struct->type T Loc))
        ((type? T) T)
        ((uncallable? T) (%uncallable-error Loc T))
        (Loc (error-with-loc Loc Message T))
        (else (error Message T))))

    ;; Return true if %cpp-or-type accepts T.
    (define (%cpp-or-type? T)
      (or (string? T) (symbol? T) (named-struct? T) (type? T)))

    ;; Create the !nbdl.tag of the type of a C++ constexpr value
    ;; or of an mlir type.
    (define (tag Value)
      (nbdl_spec_tag_type
        (%cpp-or-type
          (cond
            ((symbol? Value)
             (string-append "decltype(" (symbol->string Value) ")"))
            ((string? Value) (string-append "decltype(" Value ")"))
            (else Value)))))

    ;; Create a !nbdl.store type where string-likes are lifted to C++ types.
    (define (!nbdl.store . Alts)
      (apply nbdl_spec_create_store_type
             (map %cpp-or-type Alts)))

    ;; Create a !nbdl.raw_variant type where string-likes are lifted
    ;; to C++ types.
    (define (!variant . Alts)
      (apply nbdl_spec_raw_variant_type
             (map %cpp-or-type Alts)))

    ;; Create a !nbdl.variant_holder type where string-likes are lifted
    ;; to C++ types.
    (define (!variant-holder . Alts)
      (apply nbdl_spec_variant_holder_type
             (map %cpp-or-type Alts)))

    ;; Lazily instantiate main module for all definitions.
    (define main-module #f)

    ;; Return the module of the current definitions.
    ;; Name it with the prefix of its mangled names.
    (define (%main-module)
      (unless main-module
        (set! main-module (create-top-module
                            (if %library
                              (%library-mangled-name %library)
                              "_NBDL"))))
      main-module)

    (register-nbdl-dialect)
    (load-dialect "func")
    (load-dialect "schir")
    (load-dialect "nbdl")
    (load-dialect "arith")

    ;; Create the symbol name of a definition of the kind Kind.
    ;; Return QualName, the name qualified with its C++ namespace, for an
    ;; exported name so it is distinct from the names exported by other
    ;; modules.
    (define (%export-sym-name Name QualName Kind)
      (cond
        ((null? (%export-kinds Name)) (%internal-name Name))
        ;; Suffix the name of a match-fn exported to C++ so it is
        ;; distinct from the name of its wrapper. (see make-match-fn)
        ((eq? Kind 'match-fn) (string-append QualName ".match_fn"))
        (else QualName)))

    ;; Qualify Name with the C++ namespace of its definition.
    (define (%qualified-name Name)
      (if %library
        (string-append "::" (%library-namespace %library)
                       "::" (symbol->string Name))
        (namespace-prefix Name)))

    ;; Get the symbol name of a definition that is not exported and qualify
    ;; it with the mangled name of its library if there is one.
    (define (%internal-name Name)
      (if %library
        (string-append (%library-mangled-name %library)
                       "::" (symbol->string Name))
        Name))

    ;; Return the kinds that Name is exported as. (see exported-as?)
    (define (%export-kinds Name)
      (%filter (lambda (Kind) (exported-as? Name Kind))
               '(cpp c c-internal shader)))

    ;; The module of functions to be lowered by nbdl-lower.
    (define lower-module #f)

    ;; The module of functions lowered to LLVM.
    (define llvm-module #f)

    ;; Map each FuncOp to its copy in the lower-module as (FuncOp . Copy).
    (define %lower-module-copies '())

    ;; Copy a FuncOp into Module.
    (define (copy-to-module Module FuncOp)
      (with-module-builder
        Module
        (lambda () (copy-op FuncOp))))

    ;; Copy a FuncOp into the lower-module once.
    (define (add-to-lower-module FuncOp)
      (unless lower-module
        (set! lower-module (create-top-module "nbdl_spec_lower_module")))
      (unless (assq FuncOp %lower-module-copies)
        (set! %lower-module-copies
          (cons (cons FuncOp (copy-to-module lower-module FuncOp))
                %lower-module-copies))))

    ;; Get the copy of a FuncOp in the lower-module.
    (define (lower-module-copy FuncOp)
      (cdr (assq FuncOp %lower-module-copies)))

    ;; Get the llvm-module of the module being finalized.
    (define (finalize-llvm-module)
      (unless llvm-module
        (set! llvm-module (create-top-module "nbdl_spec_llvm_module")))
      llvm-module)

    ;; Copy the lower-module copy of a FuncOp into the llvm-module.
    (define (lower-to-llvm FuncOp CAdapter?)
      (let ((Copy (copy-to-module (finalize-llvm-module)
                                   (lower-module-copy FuncOp))))
        ;; Mark to have an abi adapter created to allow calling from C++.
        (when CAdapter?
          (mark-c-adapter Copy))
        Copy))

    ;; Get each of Xs that satisfies Pred.
    (define (%filter Pred Xs)
      (let Loop ((Rest Xs) (Result '()))
        (if (null? Rest)
          (reverse Result)
          (Loop (cdr Rest)
                (if (Pred (car Rest))
                  (cons (car Rest) Result)
                  Result)))))

    ;; Get the op of each of Defs that satisfies Pred.
    (define (%filter-ops Defs Pred)
      (map top-level-def-op (%filter Pred Defs)))

    ;; Return true if Def defines a func.func.
    (define (%fn-def? Def)
      (and (memq (top-level-def-kind Def) '(fn match-fn-wrapper)) #t))

    ;; Return true if Def defines a nbdl.define_struct or nbdl.define_alias.
    (define (%struct-def? Def)
      (eq? (top-level-def-kind Def) 'struct))

    ;; Return true if the struct of Def must be defined after inference.
    (define (%delayed-struct-def? Def)
      (and (%struct-def? Def)
           (delayed-def-op? (top-level-def-op Def))))

    ;; Copy each struct definition into the lower-module
    ;; so nbdl-lower can convert struct types to tuples.
    (define (%copy-struct-ops StructOps)
      (let Loop ((Rest StructOps))
        (unless (null? Rest)
          (copy-to-module lower-module (car Rest))
          (Loop (cdr Rest)))))

    ;; Return a procedure that emits C++ for an Op of Module via Translate.
    (define (emit-cpp Module Translate)
      (lambda (Op)
        (with-module-builder
          Module
          (lambda ()
            (Translate Op lexer-writer)
            (flush-tokens)))))

    ;; Clear the module, its definitions and exports.
    (define (%reset-module)
      (set! main-module #f)
      (%reset-lower-modules)
      (set! %top-level-defs '())
      (set! %distinct-name-count 0)
      (set! export-cpp-names '())
      (set! export-c-names '())
      (set! export-c-internal-names '())
      (set! export-shader-names '())
      (set! %write-lower-module? #f))

    ;; Clear the modules of the lowering stage and exit dialects.
    (define (%reset-lower-modules)
      (set! lower-module #f)
      (set! llvm-module #f)
      (set! %lower-module-copies '()))

    ;; Create the ops of the module's definitions and process exports.
    ;; Return the module and start a new one (even if finalizing fails.)
    ;; NOTE: This is not intended as an end user interface.
    ;;       TODO Remove explicit use in tests if possible.
    (define (finalize-module)
      (when %library
        (error "define-nbdl-library already calls finalize-module"))
      (%finalize-module (lambda (Module Defs) #f)))

    ;; Finalize the module and call OnInferred with it and its definitions
    ;; after inference.
    (define (%finalize-module OnInferred)
      (define Module (%main-module))
      (define Defs (%used-defs (reverse %top-level-defs)))
      (define CppDefs (%exported-defs Defs 'cpp))
      (define CDefs (%exported-defs Defs 'c))
      (define CInternalDefs (%exported-defs Defs 'c-internal))
      (define ShaderDefs (%exported-defs Defs 'shader))
      (define WriteLower? %write-lower-module?)
      (define FinalizeShaders #f)
      (dynamic-wind
        (lambda () #f)
        (lambda ()
          (%resolve-exports Defs)
          (set! FinalizeShaders (%begin-shader-backend ShaderDefs))
          (%create-top-level-ops Defs)
          (%check-exports-defined Defs)
          (when %library
            (apply import-library-ops Module (map %library-op %libraries))))
        %reset-module)
      ;; Forward declare every struct.
      (for-each (emit-cpp Module declare-cpp)
                (%filter-ops CppDefs %struct-def?))
      ;; Define each struct that does not depend on inference.
      (for-each (emit-cpp Module translate-cpp)
                (%filter-ops CppDefs
                             (lambda (Def)
                               (and (%struct-def? Def)
                                    (not (%delayed-struct-def? Def))))))
      ;; Infer types and simplify operations.
      (run-inference-passes Module)
      (OnInferred Module Defs)
      ;; Define each remaining struct.
      (for-each (emit-cpp Module translate-cpp)
                (%filter-ops CppDefs %delayed-struct-def?))
      (for-each (emit-cpp Module declare-cpp) (%filter-ops CppDefs %fn-def?))
      ; TODO Make notify-handlers export the same as the subject type.
      ;      (ie not hard coded to C++)
      ;; Declare the notify handlers that the inference passes created.
      (for-each (emit-cpp Module declare-cpp) (notify-handlers Module))
      ;; Functions lowered to LLVM are called from C++ via wrappers.
      (for-each (emit-cpp Module define-llvm-wrapper)
                (%filter-ops CDefs %fn-def?))
      (for-each (emit-cpp Module translate-cpp)
                (%filter-ops CppDefs %fn-def?))
      (for-each (emit-cpp Module translate-cpp) (notify-handlers Module))
      ;; Define the init functions that the structs declare.
      (for-each (emit-cpp Module translate-cpp) (struct-init-fns Module))
      ;; Lower each function once for every exit dialect module.
      (for-each add-to-lower-module (%filter-ops CDefs %fn-def?))
      (for-each add-to-lower-module (%filter-ops CInternalDefs %fn-def?))
      (for-each add-to-lower-module (%filter-ops ShaderDefs %fn-def?))
      (when lower-module
        (for-each add-to-lower-module (external-fns Module "nbdl.export_c"))
        (%copy-struct-ops (struct-ops Module #f))
        (apply run-passes lower-module "nbdl-lower" %lowering-passes)
        (when WriteLower?
          (write lower-module)
          (newline)))
      (for-each (lambda (Op) (lower-to-llvm Op #t))
                (%filter-ops CDefs %fn-def?))
      (for-each (lambda (Op) (lower-to-llvm Op #f))
                (%filter-ops CInternalDefs %fn-def?))
      ;; The shader backend may add functions to the llvm-module.
      (when FinalizeShaders
        (FinalizeShaders Module (%filter-ops ShaderDefs %fn-def?)))
      (when llvm-module
        (for-each (lambda (Op) (lower-to-llvm Op #f))
                  (external-fns Module "nbdl.export_c"))
        (run-passes llvm-module "nbdl-to-llvm" "nbdl-c-adapter")
        (inject-module llvm-module))
      (%reset-lower-modules)
      Module)

    (define %write-lower-module? #f)

    ;; Write the lower-module of finalize-module before lowering it
    ;; to the exit dialects (for debugging and testing.)
    (define (write-lower-module)
      (set! %write-lower-module? #t))

    ;; The procedure registered via register-shader-backend or #f.
    (define %shader-backend #f)

    ;; Register the shader backend (Begin ShaderFns?) that resets its state
    ;; and returns a procedure of the lowered module and functions.
    (define (register-shader-backend Begin)
      (when (and %shader-backend (not (eq? %shader-backend Begin)))
        (error "a shader backend is already registered"))
      (set! %shader-backend Begin))

    ;; Call the Begin procedure of the shader backend or raise an error if
    ;; there are definitions exported via export-shader without one.
    (define (%begin-shader-backend ShaderDefs)
      (cond
        (%shader-backend (%shader-backend (any %fn-def? ShaderDefs)))
        ((null? ShaderDefs) #f)
        (else
         (error-with-loc (top-level-def-loc (car ShaderDefs))
                         (string-append "export-shader requires a shader"
                                        " backend such as (nbdl spec spirv): {}")
                         (top-level-def-name (car ShaderDefs))))))

    ;; Denote a definition whose op Thunk creates in finalize-module.
    (define-record-type <top-level-def>
      (%make-top-level-def Loc Kind Name QualName SymName TypeName
                           Module Library Thunk Op)
      top-level-def?
      (Loc top-level-def-loc)
      (Kind top-level-def-kind)
      (Name top-level-def-name)
      (QualName %top-level-def-qual-name)
      ;; Store the symbol name or #f until finalize-module resolves exports.
      (SymName %top-level-def-sym-name %set-top-level-def-sym-name!)
      ;; Store the symbol name in the type of a struct that is used before
      ;; finalize-module or #f.
      (TypeName %top-level-def-type-name %set-top-level-def-type-name!)
      (Module top-level-def-module)
      ;; Store the library that defines it or #f.
      (Library %top-level-def-library)
      (Thunk %top-level-def-thunk)
      (Op %top-level-def-op %set-top-level-def-op!))

    ;; Get the op of a top-level-def or raise an error if finalize-module
    ;; did not create it.
    (define (top-level-def-op Def)
      (or (%top-level-def-op Def)
          (error "definition has no op (see finalize-module): {}"
                 (top-level-def-sym-name Def))))

    ;; Track the definitions of the module in reverse order of definition.
    (define %top-level-defs '())

    ;; Get the symbol name of a top-level-def.
    (define (top-level-def-sym-name Def)
      (or (%top-level-def-sym-name Def)
          (%export-sym-name (top-level-def-name Def)
                            (%top-level-def-qual-name Def)
                            (top-level-def-kind Def))))

    ;; Queue a definition of the kind Kind ('fn, 'match-fn,
    ;; 'match-fn-wrapper or 'struct) named Name and return its
    ;; top-level-def.
    ;; Call Thunk with the symbol name in finalize-module to create the op.
    (define (top-level-op Loc Name Kind Thunk)
      (define Sym (%name->symbol Name))
      (when %current-top-level-def
        (error-with-loc Loc "definition must be at the top level"))
      (let ((Def (%make-top-level-def Loc Kind Sym (%qualified-name Sym)
                                      #f #f (%main-module) %library
                                      Thunk #f)))
        (set! %top-level-defs (cons Def %top-level-defs))
        Def))

    ;; Remove the wrapper of each match-fn that is not exported to C++.
    (define (%used-defs Defs)
      (%filter (lambda (Def)
                 (or (not (eq? (top-level-def-kind Def) 'match-fn-wrapper))
                     (exported-as? (top-level-def-name Def) 'cpp)))
               Defs))

    ;; Get each of Defs that is exported as Kind.
    ;; Leave out a match-fn since only its wrapper is exported.
    (define (%exported-defs Defs Kind)
      (%filter (lambda (Def)
                 (and (not (eq? (top-level-def-kind Def) 'match-fn))
                      (exported-as? (top-level-def-name Def) Kind)))
               Defs))

    ;; Check the exports of each of Defs and set its symbol name.
    (define (%resolve-exports Defs)
      (define ExportedNames '())
      (%for-each-error
        (lambda (Def)
          (define Name (top-level-def-name Def))
          (define Loc (top-level-def-loc Def))
          (define Kind (top-level-def-kind Def))
          ;; Check a match-fn once.
          (unless (eq? Kind 'match-fn-wrapper)
            (%check-exports Loc Name Kind))
          (unless (or (eq? Kind 'match-fn) (null? (%export-kinds Name)))
            (when (memq Name ExportedNames)
              (error-with-loc Loc "exported name defined more than once: {}"
                              Name))
            (set! ExportedNames (cons Name ExportedNames)))
          (let ((SymName (top-level-def-sym-name Def))
                (TypeName (%top-level-def-type-name Def)))
            (when (and TypeName (not (equal? TypeName SymName)))
              (error-with-loc
                Loc
                "struct type is used at the top level before its export: {}"
                Name))
            (%set-top-level-def-sym-name! Def SymName)))
        Defs))

    ;; Raise an error if Name is exported in conflicting ways or in a way
    ;; that a definition of the kind Kind cannot be.
    (define (%check-exports Loc Name Kind)
      (when (and (assq Name export-cpp-names)
                 (assq Name export-c-names))
        (error-with-loc Loc "name cannot be exported to both C++ and C: {}"
                        Name))
      (when (and (assq Name export-c-internal-names)
                 (or (assq Name export-cpp-names)
                     (assq Name export-c-names)))
        (error-with-loc Loc "internal name cannot also be exported: {}"
                        Name))
      (when (and (assq Name export-cpp-names)
                 (assq Name export-shader-names))
        (error-with-loc Loc
                        "name cannot be exported to both C++ and a shader: {}"
                        Name))
      (when (and (eq? Kind 'match-fn)
                 (or (assq Name export-c-names)
                     (assq Name export-c-internal-names)))
        (error-with-loc Loc "match-fn cannot be exported to C: {}" Name))
      (when (and (eq? Kind 'match-fn) (assq Name export-shader-names))
        (error-with-loc Loc "match-fn cannot be exported to a shader: {}"
                        Name)))

    ;; Track the top-level-def whose Thunk is running or #f.
    (define %current-top-level-def #f)

    ;; Create and verify the op of Def via its Thunk.
    (define (%create-top-level-op Def)
      (dynamic-wind
        (lambda () (set! %current-top-level-def Def))
        (lambda ()
          (with-module-builder
            (top-level-def-module Def)
            (lambda ()
              (define TopLevelOp
                ((%top-level-def-thunk Def) (top-level-def-sym-name Def)))
              ;; The verify pass may also raise a more specific error.
              (verify TopLevelOp)
              (%set-top-level-def-op! Def TopLevelOp))))
        (lambda () (set! %current-top-level-def #f))))

    ;; Call Proc with each of Xs and raise the last error after all.
    (define (%for-each-error Proc Xs)
      (let Loop ((Xs Xs) (Error #f))
        (cond
          ((pair? Xs)
           (let ((NewError (guard (E (else E))
                             (Proc (car Xs))
                             #f)))
             (when (and NewError Error)
               (report-error Error))
             (Loop (cdr Xs) (or NewError Error))))
          (Error (raise Error)))))

    ;; Create the op of each of Defs.
    (define (%create-top-level-ops Defs)
      (%for-each-error %create-top-level-op Defs))

    ;; Raise an error for each exported name that none of Defs defines.
    (define (%check-exports-defined Defs)
      (define Names (map top-level-def-name Defs))
      (%for-each-error
        (lambda (Export)
          (define Name (car Export))
          (define Loc (cdr Export))
          (cond
            ((memq Name Names) #t)
            ((%exporting-library Name)
             => (lambda (Library)
                  (error-with-loc
                    Loc "exported name is defined by another library {}: {}"
                    (%library-name Library) Name)))
            (else
             (error-with-loc Loc "exported name is not defined: {}" Name))))
        (append export-cpp-names export-c-names
                export-c-internal-names export-shader-names)))

    ;; Define the value of a definition that visit raises an error for
    ;; with a format string Message and Name.
    (define-record-type <uncallable>
      (make-uncallable Message Name)
      uncallable?
      (Message uncallable-message)
      (Name uncallable-name))

    ;; Raise the error of the uncallable X at the optional location Loc.
    (define (%uncallable-error Loc X)
      (if Loc
        (error-with-loc Loc (uncallable-message X) (uncallable-name X))
        (error (uncallable-message X) (uncallable-name X))))

    (define !nbdl.closure (type "!nbdl.closure"))
    (define !nbdl.unit (type "!nbdl.unit"))
    (define !nbdl.unknown (type "!nbdl.unknown"))
    (define !auto (type "!nbdl.unknown"))
    (define i32 (type "i32"))
    (define f32 (type "f32"))

    ;; Not used types
    ; (define !nbdl.empty (type "!nbdl.empty"))

    ;; Define a thunk that should receive a location and callback
    ;; to resolve a value once its dependencies are resolved.
    ;; (e.g. arguments to visit)
    ;; Additionally, an optional MatchImpl may be provided
    ;; to specify how the result is matched given a procedure
    ;; taking the following arguments:
    ;;   MatchImpl: (Loc Store Key Fn) => ()
    ;; where Store is the Expr sans the MatchImpl.
    (define-record-type <nbdl-expr>
      (%make-expr Loc Thunk MatchImpl)
      expr?
      (Loc expr-loc)
      (Thunk expr-thunk)
      (MatchImpl expr-match-impl))

    (define-syntax %expr
      (syntax-rules ()
        ;; Thunk: (Loc Fn) -> Store
        ((%expr Loc Thunk)
         (%make-expr Loc Thunk #f))
        ((%expr Loc Thunk MatchImpl)
         (%make-expr Loc Thunk MatchImpl))))

    ;; Handle the typical %expr use case of handling a single expr.
    (define-syntax %single-expr
      (syntax-rules ()
        ((%single-expr Input)
         (%single-expr (syntax-source-loc Input) Input))
        ((%single-expr Loc Input)
         (%expr Loc
                (lambda (Loc_ Fn)
                  (%match-expr Loc_ Input Fn))))))

    ;; Handle single expr that can include member names
    ;; and scheme procedures that take resolved values.
    (define-syntax %single-expr+
      (syntax-rules ()
        ((%single-expr+ Input)
         (%single-expr+ (syntax-source-loc Input) Input))
        ((%single-expr+ Loc Input)
         (%expr Loc
                (lambda (Loc_ Fn)
                  (%match-expr+ Loc_ Input Fn))))))

    ;; Invoke the Thunk created with %expr
    (define (%invoke-expr Expr Fn)
      (unless (expr? Expr)
        (error "expecting %expr: {}" Expr))
      ; TODO If MatchImpl is set, maybe create a new type?
      (when (expr-match-impl Expr)
        (error "MatchImpl is not unwrapped: {}" Expr))
      ((expr-thunk Expr) (expr-loc Expr) Fn))

    ; Maybe lift to a LiteralOp or ConstexprOp.
    (define (maybe-build-expr Loc Arg)
      (cond
        ((symbol? Arg)
          (build-constexpr Loc Arg))
        ((exact-integer? Arg)
          (build-literal Loc (attr (number->string Arg) i32) i32))
        ((flonum? Arg)
          (build-literal Loc (attr (number->string Arg) f32) f32))
        ((string? Arg)
          (build-literal Loc (string-attr Arg)
                         (nbdl_spec_cpp_alias_type 'std::string_view)))
        ((tag-type? Arg)
          (build-tag Loc Arg))
        (else Arg)))

    ;; Create the value of a !nbdl.tag.
    (define (build-tag Loc TagType)
      (result
        (create-op "nbdl.tag"
          (loc: Loc)
          (operands:)
          (attributes:)
          (result-types: TagType))))

    ;; Maybe lift to a LiteralOp, ConstexprOp, or MemberNameOp.
    (define (maybe-build-expr+ Loc Arg)
      (if (member-name-literal? Arg)
        (build-member-name Loc Arg)
        (maybe-build-expr Loc Arg)))

    (define (%match-expr-aux Loc Expr Fn)
      (cond
        ((value? Expr)
         (Fn Expr))
        ;; Procedures pass through (via expr+).
        ((procedure? Expr)
         (Fn Expr))
        ((expr? Expr)
         (%invoke-expr Expr Fn))
        ((path-spec? Expr)
         (%match-path-spec Expr Fn))
        ((named-fn? Expr)
         (%check-library-use Loc (named-fn-def Expr))
         (Fn (build-func-name Expr)))
        ((named-struct? Expr)
         (%check-library-use Loc (named-struct-def Expr))
         (Fn (build-struct-name Loc Expr)))
        ((uncallable? Expr) (%uncallable-error Loc Expr))
        ((discarded-loc Expr)
         => (lambda (DiscardLoc)
              (error-with-loc Loc "value is discarded and cannot be used"
                     (error-note "value discarded here" DiscardLoc))))
        (else (error-with-loc Loc "unable to resolve value: {}" Expr)))
      ; Return a "discarded" value to provide a better error message.
      ; This prevents the user from passing around out of scope SSA values.
      ; FIXME nbdl.scope was created to prevent this,
      ;       but it seems needlessly restrictive for expressions
      ;       that have results like `visit`.
      ;       Or we stick with `visit` result being discard when not
      ;       operands to another `visit`. Maybe this was to prevent
      ;       combinational explosions.
      (%make-discard Loc))

    (define (%match-expr Loc ExprArg Fn)
      ;; Disallow expr+ extra cases.
      (cond
        ((procedure? ExprArg)
         (error-with-loc Loc "unexpected procedure"))
        ((member-name-literal? ExprArg)
         (error-with-loc Loc "unexpected member name: {}" ExprArg))
        (else
          (let ((Expr (maybe-build-expr Loc ExprArg)))
            (%match-expr-aux Loc Expr Fn)))))

    (define (%match-expr+ Loc ExprArg Fn)
      (define Expr (maybe-build-expr+ Loc ExprArg))
      (%match-expr-aux Loc Expr Fn))

    (define (build-unit)
      (result
        (create-op "nbdl.unit"
          (loc: 0)
          (operands:)
          (attributes:)
          (result-types: !nbdl.unit))))

    (define (build-literal Loc Arg T)
      (result
        (create-op "nbdl.literal"
          (loc: Loc)
          (operands:)
          (attributes: ("value" Arg))
          (result-types: T))))

    (define (build-constexpr Loc ExprStr)
      (when (member-name-literal? ExprStr)
        (error "unexpected member name: {}" ExprStr))
      (result
        (create-op "nbdl.constexpr"
          (loc: Loc)
          (operands:)
          (attributes: ("expr" (string-attr ExprStr)))
          (result-types: !nbdl.unknown))))

    ; Build a key for store-compose.
    (define (build-store-key Loc Key)
      (cond
        ((value? Key) Key)
        ((member-name-literal? Key)
           (build-member-name Loc Key))
        (else (build-constexpr Loc Key))))

    ;; Expects name begins with a .
    (define (build-member-name Loc Name)
      (define StrippedName
        (begin
          (unless (member-name-literal? Name)
            (error "expecting member name: {}" Name))
          (string-copy Name 1)))
      (result
        (create-op "nbdl.member_name"
          (loc: Loc)
          (operands:)
          (attributes:)
          (result-types: (member-name-type StrippedName)))))

    ;; Build the nbdl.cont that ends the region of a struct member.
    (define (build-cont Loc ResultArg)
      (create-op "nbdl.cont"
        (loc: Loc)
        (operands: ResultArg)
        (attributes:)
        (result-types:)))

    ;; Build a nbdl.construct of an object of type Typename.
    (define (build-construct Loc Typename InitArgs)
      (result
        (create-op
          "nbdl.construct"
          (loc: Loc)
          (operands: InitArgs)
          (attributes:)
          (result-types: (%cpp-or-type Typename Loc))
          )))

    ;; Build a nbdl.cast_arg of Value to the type Type.
    (define (build-cast-arg Loc Type Value)
      (result
        (create-op "nbdl.cast_arg"
          (loc: Loc)
          (operands: Value)
          (attributes:)
          (result-types: Type))))

    ;; Cast the value or expr X to its struct type with qualifier symbols,
    ;; or create the !nbdl.qual type of the named-struct or !nbdl.struct
    ;; type X, raising errors at Loc.
    (define (%qual-cast Loc X . Quals)
      (cond
        ((or (value? X) (expr? X))
         (%expr Loc
                (lambda (Loc_ Fn)
                  (%match-expr
                    Loc_ X
                    (lambda (Value)
                      (Fn (build-cast-arg
                            Loc_
                            (apply nbdl_spec_qual_type
                                   Loc_ (get-type Value) Quals)
                            Value)))))))
        ((%cpp-or-type? X)
         (apply nbdl_spec_qual_type Loc (%cpp-or-type X Loc) Quals))
        ((uncallable? X) (%uncallable-error Loc X))
        (else
          (error-with-loc Loc "invalid cast operand: {}" X))))

    (define (construct-aux Loc Typename InitArgExprs)
      (%expr
        Loc
        (lambda (Loc Fn)
          (%match-results
            InitArgExprs
            (lambda (InitArgs)
              (Fn (build-construct Loc Typename InitArgs)))))))

    ;; Construct an object of type Typename.
    (define-syntax construct
      (syntax-rules ()
        ((construct Typename InitArgN ...)
         (construct-aux
           (syntax-source-loc Typename)
           Typename
           (list (%single-expr InitArgN) ...)))))

    (define (build-store-compose Loc Key Store ParentStore)
      (define KeyVal
        (build-store-key Loc Key))
      (result
        (create-op
          "nbdl.store_compose"
          (loc: Loc)
          (operands: KeyVal Store ParentStore)
          (attributes:)
          (result-types: (!nbdl.store)))))

    (define (store-compose-aux Loc KeyExpr StoreExpr ParentStoreExpr)
      (%expr
        Loc
        (lambda (Loc Fn)
          (%match-results
            (list KeyExpr StoreExpr ParentStoreExpr)
            (lambda (Results)
              (define-values (Key Store ParentStore)
                (apply values Results))
              (Fn (build-store-compose Loc Key Store ParentStore)))))))

    (define-syntax store-compose
      (syntax-rules ()
        ((store-compose Key Store ParentStore)
         ((store-compose Key Store) ParentStore))
        ((store-compose Key Store)
         (lambda (ParentStore)
           (store-compose-aux
             (syntax-source-loc Key)
             (%single-expr+ Key)
             (%single-expr Store)
             ParentStore)))))

    ;; Convert a definition name to a symbol.
    (define (%name->symbol Name)
      (cond
        ((symbol? Name) Name)
        ((string? Name) (string->symbol Name))
        (else (error "expecting a symbol or string as a name: {}" Name))))

    ;; Create a nbdl.define_struct named SymName whose body calls BodyProc
    ;; with its self argument and init params of the types ParamTypes, and
    ;; whose init function is the named-fn InitFn unless it is #f.
    (define (%create-define-struct Loc SymName ParamTypes CppVisible Stable
                                   InitFn BodyProc)
      (define Attrs
        (append
          (list (list "sym_name" (string-attr SymName)))
          (%struct-linkage-attrs)
          (if CppVisible (list (list "cpp" (unit-attr))) '())
          (if Stable (list (list "stable" (unit-attr))) '())
          (if InitFn
            (list (list "init_fn"
                        (flat-symbolref-attr (named-fn-sym-name InitFn))))
            '())))
      ; TODO Give create-op* more explicit inputs perhaps with records.
      (define Regions
        (list
          (list (cons (nbdl_spec_struct_self_type SymName CppVisible Stable)
                      ParamTypes)
                BodyProc)))
      (create-op* "nbdl.define_struct" Loc Attrs '() '() Regions))

    ;; Define the init function of the struct StructName and return its
    ;; named-fn.
    ;; Call SelfTypeProc in finalize-module to get the type of its parameter.
    (define (%make-struct-init-fn Loc StructName SelfTypeProc BodyProc)
      (make-named-fn
        (top-level-op
          Loc
          (string-append "nbdl_struct_init_" (symbol->string StructName))
          'fn
          (lambda (SymName)
            (apply %create-func Loc SymName (list (SelfTypeProc)) '() BodyProc
                   (if (exported-as? StructName 'cpp)
                     (%linkage-attrs StructName)
                     (%internal-linkage-attrs)))))))

    ;; Return whether the member Key has an init-store hook and raise an
    ;; error if it has more than one.
    (define-syntax %struct-init-hook?
      (syntax-rules ()
        ((%struct-init-hook? Key) #f)
        ((%struct-init-hook? Key Fn) #t)
        ((%struct-init-hook? Key Fn FnN ...)
         (error-with-loc (syntax-source-loc Key)
                         "expecting at most one init-store: {}" Key))))

    ;; Visit the init-store hook of the member Key of type Type of the
    ;; struct Self, if it has one, with the member and the struct.
    (define-syntax %struct-init-hook
      (syntax-rules (=>)
        ((%struct-init-hook Self Key Type) #t)
        ((%struct-init-hook Self Key Type Fn FnN ...)
         (begin
           (close-previous-scope)
           (let ((Ctx (lift-store Self)))
             (match (get Ctx Key)
               (Type => (lambda (Member) (visit Fn Member Ctx)))))))))

    ;; Count the distinct names that the bodies of the module make.
    (define %distinct-name-count 0)

    (define (distinct-member-name-aux Loc)
      (unless %current-top-level-def
        (error-with-loc
          Loc
          "distinct-member-name must be in the body of a definition"))
      (let ((Name (string-append "nbdl_tag_"
                                 (number->string %distinct-name-count))))
        (set! %distinct-name-count (+ %distinct-name-count 1))
        (close-previous-scope)
        (create-op "nbdl.distinct_name"
          (loc: Loc)
          (operands:)
          (attributes: ("type" (type-attr (member-name-type Name))))
          (result-types:))
        (string->symbol (string-append "." Name))))

    ;; Return a member name that no other evaluation returns.
    ;; Give each inlined visit of the match-fn or closure that this is in,
    ;; and each alternative that an else covers, a name of its own.
    (define-syntax distinct-member-name
      (syntax-rules ()
        ((distinct-member-name)
         (distinct-member-name-aux (current-source-loc)))))

    ;; Build the nbdl.define_member of a struct member
    ;; (Key Value KeyLoc) of the struct Self where Key is a member name.
    (define (%struct-member Loc Self Member)
      (unless (and (pair? Member) (pair? (cdr Member))
                   (pair? (cddr Member)) (null? (cdr (cddr Member))))
        (error-with-loc Loc
                        "expecting (Key Value KeyLoc) as a struct member: {}"
                        Member))
      (let ((Key (car Member))
            (Value (cadr Member))
            (KeyLoc (caddr Member)))
        (unless (member-name-literal? Key)
          (error-with-loc KeyLoc
                          "expecting a member name as a struct key: {}" Key))
        (create-op*
          "nbdl.define_member"
          KeyLoc
          (list
            (list "key" (type-attr (member-name-type (string-copy Key 1)))))
          (list Self)
          '()
          (list
            (list '()
                  (lambda ()
                    (%match-expr KeyLoc Value
                      (lambda (V) (build-cont KeyLoc V)))))))))

    (define (define-member-aux StoreLoc Store Loc Key Value)
      (close-previous-scope)
      (%match-store StoreLoc Store
        (lambda (Self)
          (unless (store-value? Self)
            (error-with-loc
              StoreLoc
              "expecting a store to define-member (see lift-store)"))
          (%struct-member Loc Self (list Key Value Loc))
          ;; Do not terminate the block of an operand.
          (unless matching-results?
            (build-discard Loc (build-unit)))))
      (%get StoreLoc Store (list (cons Key Loc))))

    ;; Define a member of the struct Store and return its path (see get).
    ;; Require Store to be the struct whose init-store hook visits the body
    ;; that this is in.
    ;; Do not use the values of that body in its init args.
    (define-syntax define-member
      (syntax-rules (init-args:)
        ((define-member Store Key Typename (init-args: InitArgN ...))
         (define-member-aux (syntax-source-loc Store)
                            Store
                            (syntax-source-loc Key)
                            Key
                            (construct Typename InitArgN ...)))))

    ;; Define a struct named Name and return its named-struct.
    ;; Call InitParamTypesProc in finalize-module to get the types of the
    ;; init params.
    ;; Call MembersProc with the self argument and the init params to get
    ;; a list of members (Key Value KeyLoc) where each Key is a member
    ;; name.
    (define (%make-struct Loc Name InitParamTypesProc Stable InitFn
                          MembersProc)
      (make-named-struct
        (top-level-op
          Loc
          Name
          'struct
          (lambda (SymName)
            (%create-define-struct
              Loc
              SymName
              (map (lambda (T) (%cpp-or-type T Loc)) (InitParamTypesProc))
              (exported-as? (%name->symbol Name) 'cpp)
              Stable
              InitFn
              (lambda (Self . Params)
                (for-each
                  (lambda (Member)
                    (%struct-member Loc Self Member))
                  (apply MembersProc Self Params))))))
        Stable))

    ;; Create the type of the self argument of a named-struct.
    (define (%struct-self-type NamedStruct)
      (nbdl_spec_struct_self_type
        (named-struct-sym-name NamedStruct)
        (exported-as? (top-level-def-name (named-struct-def NamedStruct)) 'cpp)
        (%named-struct-stable NamedStruct)))

    ;; Define a struct whose instances may be copied or moved.
    (define (make-struct Loc Name InitParamTypes MembersProc)
      (define Stable #f)
      (define InitFn #f)
      (%make-struct Loc Name (lambda () InitParamTypes) Stable InitFn
                    MembersProc))

    ;; Define a struct whose instances are never copied or moved.
    (define (make-stable-struct Loc Name InitParamTypes MembersProc)
      (define Stable #t)
      (define InitFn #f)
      (%make-struct Loc Name (lambda () InitParamTypes) Stable InitFn
                    MembersProc))

    ;; Return whether the struct attribute symbols Attrs include stable
    ;; and raise an error for any unknown attribute.
    (define (%struct-attrs-stable? Loc Attrs)
      (for-each
        (lambda (Attr)
          (unless (eq? Attr 'stable)
            (error-with-loc Loc "unknown struct attribute: {}" Attr)))
        Attrs)
      (if (memq 'stable Attrs) #t #f))

    ;; Create the value bound to the name of a struct in its own body.
    (define (%own-struct-name Name)
      (make-uncallable "cannot use a struct in its own definition: {}" Name))

    ;; Define a struct where each key is a member name.
    ;; Give either every formal a type as (Formal : Type) or none.
    ;; Give an optional (attrs: Attr ...) before the members where
    ;; the attribute stable marks the struct stable.
    ;; Give an optional (self: Self) after it to bind Self to the struct
    ;; under construction in the init args and init-store hooks.
    ;; Give a member an optional (init-store: Fn) after its init-args to
    ;; visit the match-fn or closure Fn with the store of the member and
    ;; the store of the struct once every member is constructed.
    (define-syntax define-struct
      (syntax-rules (: attrs: self: member: init-args: init-store:)
        ((define-struct Name ((Formals : Types) ...)
           (attrs: Attrs ...)
           (self: Self)
           (member: KeyN TypenameN (init-args: InitArgsNN ...)
                    (init-store: InitStoreNN) ...) ...)
         (define Name
           (let* ((Stable (%struct-attrs-stable? (syntax-source-loc Name)
                                                 '(Attrs ...)))
                  (InitFn
                    (and (memq #t (list (%struct-init-hook? KeyN
                                                            InitStoreNN ...)
                                        ...))
                         (%make-struct-init-fn
                           (syntax-source-loc Name)
                           'Name
                           (lambda () (%struct-self-type Name))
                           (lambda (SelfArg)
                             (let* ((Self SelfArg)
                                    (Name (%own-struct-name 'Name)))
                               (%struct-init-hook SelfArg KeyN TypenameN
                                                  InitStoreNN ...)
                               ...
                               (return)))))))
             (%make-struct
               (syntax-source-loc Name)
               'Name
               (lambda ()
                 (list (%cpp-or-type Types (syntax-source-loc Types)) ...))
               Stable
               InitFn
               (lambda (SelfArg Formals ...)
                 (let* ((Self SelfArg)
                        (Name (%own-struct-name 'Name)))
                   (list
                     (list KeyN
                           (construct TypenameN InitArgsNN ...)
                           (syntax-source-loc KeyN))
                     ...)))))))
        ((define-struct Name ((Formals : Types) ...)
           (attrs: Attrs ...)
           (member: MemberArgsN ...) ...)
         (define-struct Name ((Formals : Types) ...) (attrs: Attrs ...)
           (self: UnusedSelf)
           (member: MemberArgsN ...) ...))
        ((define-struct Name ((Formals : Types) ...)
           (self: Self)
           (member: MemberArgsN ...) ...)
         (define-struct Name ((Formals : Types) ...) (attrs:) (self: Self)
           (member: MemberArgsN ...) ...))
        ((define-struct Name ((Formals : Types) ...)
           (member: MemberArgsN ...) ...)
         (define-struct Name ((Formals : Types) ...) (attrs:)
           (member: MemberArgsN ...) ...))
        ((define-struct Name (Formals ...) Member ...)
         (define-struct Name ((Formals : !nbdl.unknown) ...) Member ...))))

    ;; Define a strong alias named Name of the type Type
    ;; and return its named-struct.
    (define (make-alias Loc Name Type)
      (%make-alias Loc Name (lambda () Type)))

    ;; Define a strong alias of the type that TypeProc returns in
    ;; finalize-module.
    (define (%make-alias Loc Name TypeProc)
      (define Stable #f)
      (make-named-struct
        (top-level-op
          Loc
          Name
          'struct
          (lambda (SymName)
            (define T (%cpp-or-type (TypeProc) Loc))
            (define Attrs
              (append
                (list (list "sym_name" (string-attr SymName))
                      (list "aliased_type" (type-attr T)))
                (%struct-linkage-attrs)
                (if (exported-as? (%name->symbol Name) 'cpp)
                  (list (list "cpp" (unit-attr)))
                  '())))
            (create-op* "nbdl.define_alias" Loc Attrs '() '() '())))
        Stable))

    ;; Define a strong alias of a type.
    (define-syntax define-alias
      (syntax-rules ()
        ((define-alias Name Type)
         (define Name
           (%make-alias (syntax-source-loc Name) 'Name (lambda () Type))))))

    ;; Denote the name of a struct defined via define-struct or
    ;; define-alias that is never copied or moved if Stable.
    (define-record-type <named-struct>
      (make-named-struct Def Stable)
      named-struct?
      (Def named-struct-def)
      (Stable %named-struct-stable))

    (define (named-struct-sym-name NamedStruct)
      (top-level-def-sym-name (named-struct-def NamedStruct)))

    ;; Get the nbdl.define_struct or nbdl.define_alias of a named-struct.
    (define (named-struct-op NamedStruct)
      (top-level-def-op (named-struct-def NamedStruct)))

    ;; Get the types of the members of a named-struct in order of definition.
    (define (struct-member-types NamedStruct)
      (nbdl_spec_struct_member_types (named-struct-op NamedStruct)))

    ;; Map a named-struct to a !nbdl.struct type.
    ;; Raise errors at Loc unless it is #f.
    (define (named-struct->type NamedStruct Loc)
      (define Def (named-struct-def NamedStruct))
      (define SymName (top-level-def-sym-name Def))
      (define Module (top-level-def-module Def))
      (define Library (%top-level-def-library Def))
      (define Message "struct is not defined: {}")
      (cond
        ((not (eq? Library %library))
         (%check-library-use (or Loc (current-source-loc)) Def)
         (nbdl_spec_struct_def_type
           (module-lookup (%library-op Library) SymName)))
        ;; Reject a struct that is not in the module.
        ((and (not (eq? Module main-module)) Loc)
         (error-with-loc Loc Message SymName))
        ((not (eq? Module main-module))
         (error Message SymName))
        (else
         ;; Record the name for %resolve-exports.
         (unless (%top-level-def-sym-name Def)
           (%set-top-level-def-type-name! Def SymName))
         (nbdl_spec_struct_type SymName
                                (exported-as? (top-level-def-name Def) 'cpp)
                                (%named-struct-stable NamedStruct)))))

    (define (build-struct-name Loc NamedStruct)
      (define Name (named-struct-sym-name NamedStruct))
      (result (create-op
                "nbdl.struct_name"
                (loc: Loc)
                (operands:)
                (attributes:
                  ("name" (flat-symbolref-attr Name)))
                (result-types: (struct-name-type Name)))))

    ;; Denote the name of a func.func or nbdl.define_match_fn for use in
    ;; an expr+.
    (define-record-type <named-fn>
      (make-named-fn Def)
      named-fn?
      (Def named-fn-def))

    (define (named-fn-sym-name NamedFn)
      (top-level-def-sym-name (named-fn-def NamedFn)))

    ;; Get the func.func or nbdl.define_match_fn of a named-fn.
    (define (named-fn-op NamedFn)
      (top-level-def-op (named-fn-def NamedFn)))

    (define (build-func-name NamedFn)
      (define Name (named-fn-sym-name NamedFn))
      (define Loc (top-level-def-loc (named-fn-def NamedFn)))
      (result (create-op
                "nbdl.func_name"
                (loc: Loc)
                (operands:)
                (attributes:
                  ("name" (flat-symbolref-attr Name)))
                (result-types: (func-name-type Name)))))

    ;; Transform each element in a list calling ParamsFn with the results.
    ;; MapFn must take a single argument and a callback.
    (define (%map-params MapFn Params ParamsFn)
      (let Loop ((ParamValsRev '()) ; Reverse ordered
                 (CurParam (car Params))
                 (Rest (cdr Params)))
        (define (NextFn ParamVal)
          (define NewParamValsRev
            (cons ParamVal ParamValsRev))
          (cond
            ((pair? Rest)
              (Loop NewParamValsRev
                    (car Rest)
                    (cdr Rest)))
            ((null? Rest)
              (ParamsFn (reverse NewParamValsRev)))
            (else (error "expecting proper list" Rest))))
        (MapFn CurParam NextFn)))

    ; ParamsSpec is a list of PathSpecs
    ; ParamsFn is the callback taking the list of results.
    (define (%match-params-spec ParamsSpec ParamsFn)
      (if (null? ParamsSpec)
        (ParamsFn '())
        (%map-params %match-path-spec ParamsSpec ParamsFn)))

    (define (%match-path-spec PathSpec Fn)
      (cond
        ((value? PathSpec)
         (Fn PathSpec))
        ((expr? PathSpec)
         (%invoke-expr PathSpec Fn))
        ; Procedures pass through (via expr+).
        ((procedure? PathSpec)
         PathSpec)
        ((path-spec? PathSpec)
         (let ((RootStore (path-spec-root PathSpec))
               (Nodes (path-spec-nodes PathSpec))
               (Loc (%path-first-loc PathSpec)))
          (if (expr? RootStore)
            (%invoke-expr RootStore
              (lambda (Root)
                (%match-path-root Root Nodes Loc Fn)))
            (%match-path-root RootStore Nodes Loc Fn))))
        (else (error "expecting nbdl pathspec: {}" PathSpec))))

    ;; Match the Nodes of a path starting at its root.
    (define (%match-path-root RootStore Nodes Loc Fn)
      (when (and (value? RootStore)
                 (not (store-value? RootStore)))
        (error-with-loc Loc
                        "expecting a store as the root of a path (see lift-store)"))
      (cond
        ((and (value? RootStore)
              (pair? Nodes))
          (%match-path-spec-rec RootStore Nodes Fn))
        ((value? RootStore)
          (Fn RootStore))
        (else
          (error "expecting a root store object in path: {}" RootStore))))

    ;; Match each of Nodes as (PathNode . Loc) starting at the store Root.
    (define (%match-path-spec-rec Root Nodes Fn)
      (let Loop ((CurStore Root)
                 (Nodes Nodes))
        (define Loc (cdar Nodes))
        (%match-path-node CurStore Loc (caar Nodes)
          (lambda (StoreResult)
            (if (pair? (cdr Nodes))
              (Loop StoreResult (cdr Nodes))
              ; Finish by match with unit-key to "unwrap" store.
              (%match-unit Loc StoreResult Fn))))))

    ;; Match a store with unit-key.
    (define (%match-unit Loc Store Fn)
      (%match-key Loc Store '() Fn))

    ;; We have mlir.values for both Store and Key
    (define (%match-key Loc Store Key Fn)
      (create-op "nbdl.match"
        (loc: Loc)
        (operands: Store Key)
        (attributes:)
        (result-types:)
        (region: "overloads" ((ResolvedStore : (!nbdl.store)))
          (Fn ResolvedStore))))

    (define (member-name-literal? PathNode)
      (and (symbol? PathNode)
           (eq? (string-ref PathNode 0) #\.)))

    ;; Match the key PathNode on Store.
    (define (%match-path-node Store Loc PathNode Fn)
      (close-previous-scope)
      (let ((PathNode
              (maybe-build-expr+ Loc PathNode)))
        (cond
          ; TODO A define-match-fn should lift a proc to take Fn.
          ;; A scheme procedure is akey where
          ;; its `get` implementation is determined by
          ; invoking it.
          ((procedure? PathNode)
           (Fn (PathNode Store))) ; TODO Test this.
          ; Member name is the only key kind where nbdl.get is required
          ; but we have to apply the identity first to unwrap the store.
          ; (Which means the member name is applied to all alternatives.)
          ((member-name? PathNode)
            (%match-unit Loc Store
              (lambda (MatchedStore)
                (define MemberStore
                  (build-node-get MatchedStore Loc
                                  PathNode))
                (Fn MemberStore))))
          ; Any other resolved mlir.value.
          ((value? PathNode)
            (%match-key Loc Store PathNode Fn))
          ; Match a nested PathSpec then continue.
          ((path-spec? PathNode)
            (%match-path-spec PathNode
              (lambda (KeyVal)
                (%match-path-node Store Loc KeyVal Fn))))
          (else (error "unsupported path node kind: {}" PathNode))
          )))

    (define (build-node-get Store Loc KeyVal)
      (result
        (create-op "nbdl.get"
          (loc: Loc)
          (operands: Store KeyVal)
          (attributes:)
          (result-types: (!nbdl.store)))))

    (define (build-resolve-params Loc FnVal ParamVals)
      (unless (or (pair? ParamVals)
                  (null? ParamVals))
        (error-with-loc Loc "expecting list of params: {}" ParamVals))
      (let ()
        (define Result
          (result
            (create-op "nbdl.visit"
                       (loc: Loc)
                       (operands: FnVal ParamVals)
                       (attributes:)
                       (result-types: !nbdl.unit))))
        (build-discard Loc Result)))

    ;; Denote a path of nodes from Root where Root is a store
    ;; (an mlir.value or expr).
    ;; Nodes is a list of (PathNode . Loc).
    (define-record-type <path-spec>
      (make-path-spec Root Nodes Loc)
      path-spec?
      (Root path-spec-root)
      (Nodes path-spec-nodes)
      (Loc path-spec-loc))

    ;; Get the location of the first node of Path or of Path.
    (define (%path-first-loc Path)
      (if (pair? (path-spec-nodes Path))
        (cdar (path-spec-nodes Path))
        (path-spec-loc Path)))

    ;; Create a path appending Nodes to Path which is a store or a path.
    (define (%get Loc Path Nodes)
      (cond
        ((or (value? Path) (expr? Path))
         (make-path-spec Path Nodes Loc))
        ((path-spec? Path)
         (make-path-spec (path-spec-root Path)
                         (append (path-spec-nodes Path) Nodes)
                         (path-spec-loc Path)))
        (else (error-with-loc Loc "invalid path object: {}" Path))))

    ;; Create a new path appending keys to the input path.
    (define-syntax get
      (syntax-rules ()
        ((get Path Key ...)
         (%get (syntax-source-loc Path)
               Path
               (list (cons Key (syntax-source-loc Key)) ...)))))

    ;; Apply a "Store" function to a list of Store operands.
    ;; - This will have a return value that is not necessarily stored.
    ;; - (e.g. string concatentation for creating an html attribute.)
    ;; TODO REMOVE apply-func
    (define-syntax apply-func
      (syntax-rules ()
        ((apply-func FnStore Store1 StoreN ...)
          (create-op "nbdl.apply_func"
            (loc: (syntax-source-loc FnStore))
            (operands: FnStore Store1 StoreN ...)
            (attributes:)
            (result-types: (!nbdl.store))))))

    (define matching-results? #f)

    ;; Indicate that we require intermediate result values
    ;; from a ParamsSpec usually to become operands
    ;; to a call to visit. Fn will be called with mlir.values
    ;; or, in the case of expr+, a scheme procedure. (TODO)
    (define (%match-results ParamsSpec Fn)
      (define prev matching-results?)
      (dynamic-wind
        (lambda ()
          (set! matching-results? #t))
        (lambda ()
          (%match-params-spec ParamsSpec Fn))
        (lambda ()
          (set! matching-results? prev))))

    (define (%top-level Thunk)
      (define prev matching-results?)
      (dynamic-wind
        (lambda ()
          (set! matching-results? #f))
        Thunk
        (lambda ()
          (set! matching-results? prev))))

    ;; Define the result of an expression that is discarded at Loc.
    (define-record-type <nbdl-discard>
      (%make-discard Loc)
      discarded?
      (Loc %discard-loc))

    (define (build-discard Loc Value)
      (create-op "nbdl.discard"
                   (loc: Loc)
                   (operands: Value)
                   (attributes:)
                   (result-types:))
      (%make-discard Loc))

    (define (discard-aux Loc Expr)
      (%match-results
        (list Expr)
        (lambda (Results)
          (define Value (car Results) )
          (build-discard Loc Value))))

    ;; Discard the result of an expression
    ;; (typically from `visit`.)
    (define-syntax discard
      (syntax-rules ()
        ((discard Value)
         (discard-aux (syntax-source-loc Value)
                      (%single-expr Value)))))

    (define (discarded-loc Obj)
      (and (discarded? Obj) (%discard-loc Obj)))

    ;; Get the array attribute of the indices of the true elements of Flags.
    (define (%index-array-attr Flags)
      (let loop ((Flags Flags) (I 0) (Str #f))
        (cond
          ((pair? Flags)
           (loop (cdr Flags) (+ I 1)
                 (cond
                   ((not (car Flags)) Str)
                   (Str (string-append Str ", " (number->string I)))
                   (else (number->string I)))))
          (Str (attr (string-append "array<i32: " Str ">")))
          (else #f))))

    ;; Get the array attribute of the indices of the elements of MutKinds
    ;; that are Kind.
    (define (%mut-args-attr MutKinds Kind)
      (%index-array-attr (map (lambda (K) (eq? K Kind)) MutKinds)))

    (define (build-visit MatchingResults? Sfinae? MutKinds Loc Results)
      (define SfinaeAttr
        (if Sfinae?
          (unit-attr)
          #f))
      (define MutArgsAttr (%mut-args-attr MutKinds 'mut))
      (define ChildStableMutArgsAttr (%mut-args-attr MutKinds 'child-stable))
      ;; The result is not a store.
      (define ResultType
        (if MatchingResults?
          !nbdl.unknown
          !nbdl.unit))
      (define VisitResult
        (result
          (create-op "nbdl.visit"
                     (loc: Loc)
                     (operands: Results)
                     (attributes: ("sfinae" SfinaeAttr)
                                  ("mutArgs" MutArgsAttr)
                                  ("childStableMutArgs"
                                   ChildStableMutArgsAttr))
                     (result-types: ResultType))))
      (if MatchingResults?
        VisitResult
        (build-discard Loc VisitResult)))

    (define (visit-aux-aux MatchingResults? Sfinae? MutKinds Loc ParamsSpec)
      (close-previous-scope)
      ;; This %expr is for the whole visit expr (ie its result).
      (if MatchingResults?
        (%expr Loc
          (lambda (Loc Fn)
            (%match-results
              ParamsSpec
              (lambda (Results)
                (define Callee (car Results))
                (if (procedure? Callee)
                  ;; The result may be a value, a literal,
                  ;; or another expr.
                  (%match-expr Loc (apply Callee (cdr Results)) Fn)
                  (Fn (build-visit MatchingResults? Sfinae? MutKinds Loc
                                   Results)))))))
        (begin
          (%match-results ; Sfinae is #f
            ParamsSpec
            (lambda (Results)
              (define Callee (car Results))
              (if (procedure? Callee)
                ;; The procedure is applied for its side effects
                ;; (e.g. a visit in its body is discarded.)
                (%top-level
                  (lambda () (apply Callee (cdr Results))))
                (build-visit MatchingResults? #f MutKinds Loc Results))))
          (%make-discard Loc))))

    ;; Mark an operand of visit as one the callee may mutate.
    (define-syntax mut!
      (syntax-rules ()
        ((mut! Store)
         (error-with-loc (syntax-source-loc Store)
                         "mut! is only valid as an operand of visit"))))

    ;; Get a visit operand as a pair of its kind of mutation (mut,
    ;; child-stable or #f) and its expr.
    (define-syntax %visit-operand
      (syntax-rules (mut! child-stable-mut!)
        ((%visit-operand (mut! Store))
         (cons 'mut (%single-expr Store)))
        ((%visit-operand (child-stable-mut! Store))
         (cons 'child-stable (%single-expr Store)))
        ((%visit-operand Store)
         (cons #f (%single-expr Store)))))

    (define-syntax visit-aux
      (syntax-rules ()
        ((visit-aux Sfinae? Callee StoreN ...)
         (let ()
           (define CalleeLoc (syntax-source-loc Callee))
           (define Operands (list (%visit-operand StoreN) ...))
           (define ParamsSpec
             (cons (%single-expr+ Callee) (map cdr Operands)))
           (visit-aux-aux matching-results? Sfinae? (map car Operands)
                          CalleeLoc ParamsSpec)
           ))))

    ;; Analogous to std::visit but it takes stores
    ;; for all of its parameters including the callee.
    ;;
    ;; The callee accepts a member name which is mapped
    ;; to a member expression with the first argument as
    ;; the owning object.
    ;;
    ;; Let the callee mutate an operand wrapped in mut! or, from
    ;; (nbdl spec impl), child-stable-mut!.
    ;;
    ;; Return the result only if it is not discarded.
    (define-syntax visit
      (syntax-rules ()
        ((visit Callee StoreN ...)
         (visit-aux #f Callee StoreN ...))))

    ;; Create sfinae friendly visit when used as the direct input
    ;; to match-if conditional argument. The boundaries of the
    ;; sfinae check are limited to the call itself with all operands
    ;; being resolved.
    (define-syntax sfinae-visit
      (syntax-rules ()
        ((sfinae-visit Callee StoreN ...)
         (visit-aux #t Callee StoreN ...))))

    ;; Assign Src to Dest with a plain C++ assignment.
    (define (assign-aux Loc DestExpr SrcExpr)
      (when matching-results?
        (error-with-loc Loc "assign! has no result"))
      (close-previous-scope)
      (%match-results
        (list DestExpr SrcExpr)
        (lambda (Results)
          (create-op "nbdl.assign"
                     (loc: Loc)
                     (operands: Results)
                     (attributes:)
                     (result-types:))))
      (%make-discard Loc))

    ;; Assign the object of Src to the object of Dest, invalidating every
    ;; store read from either.
    (define-syntax assign!
      (syntax-rules ()
        ((assign! Dest Src)
         (assign-aux (syntax-source-loc Dest)
                     (%single-expr Dest)
                     (%single-expr Src)))))

    (define (listen-aux Loc Type ListenerExpr HandlerExpr)
      (when matching-results?
        (error-with-loc Loc "listen has no result"))
      (close-previous-scope)
      (%match-results
        (list ListenerExpr HandlerExpr)
        (lambda (Results)
          (unless (store-value? (car Results))
            (error-with-loc Loc "expecting a store to listen (see lift-store)"))
          (create-op "nbdl.listen"
                     (loc: Loc)
                     (operands: (car Results) (cadr Results))
                     (attributes:
                       ("message" (type-attr (%cpp-or-type Type Loc))))
                     (result-types:))))
      (%make-discard Loc))

    ;; Register the match-fn Handler to be visited with the node at the
    ;; path of Listener and the message for each message of Type that is
    ;; notified on the root of Listener while that path matches.
    (define-syntax listen
      (syntax-rules ()
        ((listen Type Listener Handler)
         (listen-aux (syntax-source-loc Listener)
                     Type
                     (%single-expr Listener)
                     (%single-expr+ Handler)))))

    (define (notify-aux Loc SubjectExpr MessageExpr)
      (when matching-results?
        (error-with-loc Loc "notify has no result"))
      (close-previous-scope)
      (%match-results
        (list MessageExpr SubjectExpr)
        (lambda (Results)
          (unless (store-value? (cadr Results))
            (error-with-loc Loc "expecting a store to notify (see lift-store)"))
          (create-op "nbdl.notify"
                     (loc: Loc)
                     (operands: Results)
                     (attributes:)
                     (result-types:))))
      (%make-discard Loc))

    ;; Notify the listeners of the type of Message on the root of Subject.
    (define-syntax notify
      (syntax-rules ()
        ((notify Subject Message)
         (notify-aux (syntax-source-loc Subject)
                     (%single-expr Subject)
                     (%single-expr Message)))))

    ;; Make a store callable (in scheme) strictly for use
    ;; with syntax that use => on procs or stores
    ;; representing a visitor.
    (define (make-visit-proc Store)
      (if (procedure? Store)
        Store
        (lambda (Arg)
          (visit Store Arg))))

    (define (match-each-aux Loc RangeExpr Fn)
      (close-previous-scope)
      (%match-results (list RangeExpr)
        (lambda (Results)
          (define Range (car Results))
          (unless (store-value? Range)
            (error-with-loc Loc
                            "expecting a store to match-each (see lift-store)"))
          (%top-level
            (lambda ()
              (create-op "nbdl.match_each"
                         (loc: Loc)
                         (operands: Range)
                         (attributes:)
                         (result-types:)
                         (region: "body" ((Element : (!nbdl.store)))
                                  ((make-visit-proc Fn) Element))))))))

    ;; Match each element of a store wrapping a range-like object
    ;; (e.g. a C++ range or a memref.) (side effects only)
    ;; Fn is a unary procedure or a store to visit with each element.
    (define-syntax match-each
      (syntax-rules ()
        ((match-each Range Fn)
         (match-each-aux (syntax-source-loc Range)
                         (%single-expr Range)
                         Fn))))

    ;; Match the store of PathSpec with the clauses
    ;; keyed by the result of KeyExpr (#f for the unit key).
    (define-syntax match-aux
      (syntax-rules (=>)
        ((match-aux PathSpec KeyExpr
          (TypeN => FnN) ...)
         (let ((PathSpecExpr PathSpec)
               (KeyExpr_ KeyExpr))
          (close-previous-scope)
          (%match-results (if KeyExpr_
                            (list PathSpecExpr KeyExpr_)
                            (list PathSpecExpr))
          (lambda (Results)
            (define Store (car Results))
            (unless (store-value? Store)
              ;; Use the source location of the %expr.
              (error-with-loc (expr-loc PathSpecExpr)
                              "expecting a store to match (see lift-store)"))
            (%top-level
              (lambda()
                ; Canonicalize C++ typenames so types can be compared.
                (define (GetArgType T)
                  (cond
                    ((eq? T "") (!nbdl.store))
                    ((or (symbol? T) (string? T))
                     (!nbdl.store T))
                    (else (!nbdl.store T))))
                (define Key (if KeyExpr_ (cadr Results) '()))
                (create-op "nbdl.match"
                  (loc: (expr-loc PathSpecExpr))
                  (operands: Store Key)
                  (attributes:)
                  (result-types:)
                  (region: "overloads" ((OverloadArg : (GetArgType TypeN)))
                    ((make-visit-proc FnN) OverloadArg)) ...)))))))))

    ;; Match a resolved object by its type.
    ;; - It is an error if a type appears more that once as an alternative.
    ;;   (Think type switch)
    ;; - Each clause should be
    ;;    (<cpp-typename> => proc) or
    ;;    (else => proc)
    ;;   where proc is a unary lambda receiving the matched store.
    ;; - All Types should not have cvref qualifiers.
    (define-syntax match
      (syntax-rules (else => store: key:)
        ((match PathSpec
          (else => DefaultFn))
         (match PathSpec
           ("" => DefaultFn)))
        ((match PathSpec
          (Type1 => Fn1)
          (TypeN => FnN) ...
          (else => DefaultFn))
         (match PathSpec
           (Type1 => Fn1)
           (TypeN => FnN) ...
           ("" => DefaultFn)))
        ((match PathSpec
           (Type1 => Fn1)
           (TypeN => FnN) ...)
         (match-aux (%single-expr PathSpec)
           #f
           (Type1 => Fn1)
           (TypeN => FnN) ...))
        ))

    ;; Match the value of Store rejecting a path (see get).
    (define (%match-store Loc Store Fn)
      (when (path-spec? Store)
        (error-with-loc Loc "expecting a store"))
      (%match-expr Loc Store Fn))

    ;; Match the node at Path (the result of get-path) from the root
    ;; Store, visiting ThenFn with the node or ElseFn with
    ;; nbdl::not_matched if an alternative along the path is not the one
    ;; that the path selects. ElseFn defaults to noop.
    (define-syntax match-path
      (syntax-rules ()
        ((match-path Store Path ThenFn)
         (match-path Store Path ThenFn noop))
        ((match-path Store Path ThenFn ElseFn)
         (match-aux (%expr (syntax-source-loc Store)
                           (lambda (Loc Fn)
                             (%match-store Loc Store Fn)))
           (%single-expr Path)
           ("" => ThenFn)
           ("" => ElseFn)))))

    ; Visit store and do nothing even if there is
    ; butterscotch in a crystal bowl on the table.
    (define (noop Store)
      (create-op "nbdl.noop"
        (loc: 0)
        (operands: Store)
        (attributes:)
        (result-types:))
      (when #f #f))

    (define (build-match-if Loc CondResult ThenThunk ElseThunk)
      (define ThenArgT
        (get-type CondResult))
      (create-op "nbdl.match_if"
                 (loc: Loc)
                 (operands: CondResult)
                 (attributes:)
                 (result-types:)
                 (region: "then" ((ThenArg : ThenArgT))
                          (%top-level
                            (lambda () (ThenThunk ThenArg))))
                 (region: "else" () (%top-level ElseThunk))))

    ;; Terminate a region that has nothing to do.
    (define (build-discard-unit Loc)
      (build-discard Loc (build-unit)))

    (define (match-if-aux Loc CondExprFn ThenThunk ElseThunk)
      (define CondExpr
        (%expr Loc CondExprFn))
      (define ParamsSpec
        (list CondExpr))
      (close-previous-scope)
      (%match-results
        ParamsSpec
        (lambda (Results)
          (define CondResult (car Results))
          (build-match-if Loc CondResult ThenThunk ElseThunk)))
      (if #f #f)) ; return undefined

    ; The syntax match-if is not so different from
    ; if except that it operates on expressions that
    ; resolve stores (ie via get, visit, et al.)
    ; Discard a unit value if Else is not specified.
    (define-syntax match-if
      (syntax-rules ()
        ((match-if Cond Then)
         (match-if-aux (syntax-source-loc Cond)
                       (lambda (Loc Fn)
                         (%match-expr Loc Cond Fn))
                       (lambda (ThenArg) Then)
                       (lambda ()
                         (build-discard-unit (syntax-source-loc Cond)))))
        ((match-if Cond Then Else)
         (match-if-aux (syntax-source-loc Cond)
                        (lambda (Loc Fn)
                          (%match-expr Loc Cond Fn))
                        (lambda (ThenArg) Then)
                        (lambda () Else)))))

    ; This is basically a copy of R7RS `cond` syntax
    ; adapted to use match-if.
    (define-syntax match-cond
      (syntax-rules (else =>)
        ((match-cond (else result1 result2 ...))
         (begin result1 result2 ...))
        ((match-cond (test => result))
         (match-if-aux (syntax-source-loc test)
                       (lambda (Loc Fn) (%match-expr Loc test Fn))
                       (lambda (ThenArg) ((make-visit-proc result) ThenArg))
                       (lambda () (build-discard-unit (syntax-source-loc test)))))
        ((match-cond (test => result) clause1 clause2 ...)
         (match-if-aux (syntax-source-loc test)
                       (lambda (Loc Fn) (%match-expr Loc test Fn))
                       (lambda (ThenArg) ((make-visit-proc result) ThenArg))
                       (lambda () (match-cond clause1 clause2 ...))))
        ((match-cond (test)) test)
        ((match-cond (test) clause1 clause2 ...)
         (match-cond (test => (lambda (DiscardMe)
                                (build-discard-unit (syntax-source-loc test))))
                     clause1 clause2 ...))
        ((match-cond (test result1 result2 ...))
         (match-if test (begin result1 result2 ...)))
        ((match-cond (test result1 result2 ...)
               clause1 clause2 ...)
         (match-if test
           (begin result1 result2 ...)
           (match-cond clause1 clause2 ...)))))

    ;; Define a match-fn named Name and return its named-fn.
    ;; Call BodyProc with ArgCount parameters as unresolved stores.
    ;; Define a wrapper function with the exported name that visits the
    ;; match-fn with each raw parameter lifted to a store. Remove it in
    ;; finalize-module unless Name is exported to C++.
    (define (make-match-fn Loc Name ArgCount BodyProc)
      (define MatchFn
        (make-named-fn
          (top-level-op
            Loc
            Name
            'match-fn
            (lambda (SymName)
              (define Op
                (create-op*
                  "nbdl.define_match_fn"
                  Loc
                  (list (list "sym_name" (string-attr SymName)))
                  '()
                  '()
                  (list (list (make-list ArgCount (!nbdl.store)) BodyProc))))
              (verify-recursive-visits Op)
              Op))))
      (top-level-op
        Loc
        Name
        'match-fn-wrapper
        (lambda (WrapperName)
          (apply
            %create-func
            Loc
            WrapperName
            (make-list ArgCount !nbdl.unknown)
            '()
            (lambda Args
              (visit-aux-aux
                matching-results? #f '() Loc
                (cons (%single-expr+ Loc MatchFn)
                      (map (lambda (Arg)
                             (%single-expr Loc (lift-store-aux Loc Arg)))
                           Args))))
            (%internal-linkage-attrs))))
      MatchFn)

    ;; Define a generic function to receive a matched set of parameters.
    ;; All parameters are unresolved stores which may be matched within
    ;; the body (e.g. via match-params.)
    ;; Inline every visit on the function and inline recursive tail
    ;; visits as a loop.
    (define-syntax define-match-fn
      (syntax-rules ()
        ((define-match-fn Name (Arg ...) Body ...)
         (define Name
           (make-match-fn
             (syntax-source-loc Name)
             'Name
             (length '(Arg ...))
             (lambda (Arg ...) Body ...))))))

    ;; Create a closure as an expr whose body captures the values in
    ;; scope with the same invocable semantics as define-match-fn.
    (define-syntax match-fn
      (syntax-rules ()
        ((match-fn (Arg ...) Body1 BodyN ...)
         (%expr
           (syntax-source-loc Body1)
           (lambda (Loc Fn)
             (Fn (result
                   (create-op
                     "nbdl.closure"
                     (loc: Loc)
                     (operands:)
                     (attributes:)
                     (result-types: !nbdl.closure)
                     (region: "body" ((Arg : (!nbdl.store)) ...)
                              (%top-level
                                (lambda () Body1 BodyN ...)))))))))))

    ;; Get a raw value from the body as an expr where Yield is bound to a
    ;; callback that receives the value via visit. (see nbdl.extract)
    (define-syntax extract
      (syntax-rules ()
        ((extract (Yield) Body1 BodyN ...)
         (%expr
           (syntax-source-loc Yield)
           (lambda (Loc Fn)
             (Fn (result
                   (create-op
                     "nbdl.extract"
                     (loc: Loc)
                     (operands:)
                     (attributes:)
                     (result-types: !nbdl.unknown)
                     (region: "body" ((Yield : !nbdl.closure))
                              (%top-level
                                (lambda () Body1 BodyN ...)))))))))))

    ;; Define a normal function whose parameter and result types are
    ;; mlir types where string-likes are lifted to C++ types.
    ;; Use lift-store on a parameter to use it with Nbdl operations.
    ;; A result type of !nbdl.unknown is inferred from the returned values
    ;; by the inference passes. (see register-inference-pass)
    ;; An optional (with-return K) clause before the body binds K to a
    ;; continuation where (visit K Expr ...) is (return Expr ...)
    ;; so it may be passed to match-fns that end the function.
    ;; Each visit on K must be in tail position.
    (define-syntax define-fn
      (syntax-rules (: -> with-return)
        ((define-fn Name ((Arg : ArgT) ...) -> (RetT ...)
           (with-return K) Body1 BodyN ...)
         (%define-fn Name ((Arg : ArgT) ...) (RetT ...) (K)
           Body1 BodyN ...))
        ((define-fn Name ((Arg : ArgT) ...) -> (RetT ...) Body1 BodyN ...)
         (%define-fn Name ((Arg : ArgT) ...) (RetT ...) ()
           Body1 BodyN ...))))

    ;; Define a function for define-fn binding each K to a return closure.
    (define-syntax %define-fn
      (syntax-rules (:)
        ((%define-fn Name ((Arg : ArgT) ...) (RetT ...) (K ...)
           Body1 BodyN ...)
         (define Name
           (%make-fn
             (syntax-source-loc Name)
             'Name
             (lambda ()
               (list (%cpp-or-type ArgT (syntax-source-loc ArgT)) ...))
             (lambda ()
               (list (%cpp-or-type RetT (syntax-source-loc RetT)) ...))
             (lambda (Arg ...)
               (let ((K (%return-closure (syntax-source-loc K))) ...)
                 Body1 BodyN ...)))))))

    ;; Define a normal function named Name and return its named-fn.
    ;; Lift string-likes in ArgTypes and ResultTypes to C++ types and
    ;; call BodyProc with the parameters.
    (define (make-fn Loc Name ArgTypes ResultTypes BodyProc)
      (%make-fn Loc Name (lambda () ArgTypes) (lambda () ResultTypes)
                BodyProc))

    ;; Define a function like make-fn with the types that ArgTypesProc and
    ;; ResultTypesProc return in finalize-module.
    (define (%make-fn Loc Name ArgTypesProc ResultTypesProc BodyProc)
      (define (Lift T) (%cpp-or-type T Loc))
      (make-named-fn
        (top-level-op
          Loc
          Name
          'fn
          (lambda (SymName)
            (apply %create-func Loc SymName
                   (map Lift (ArgTypesProc))
                   (map Lift (ResultTypesProc))
                   BodyProc
                   (%linkage-attrs (%name->symbol Name)))))))

    ;; Create a func.func named SymName whose body calls BodyProc with its
    ;; parameters of the types ArgTypes.
    ;; Add each of Attrs (Name Attr) to its attributes.
    (define (%create-func Loc SymName ArgTypes ResultTypes BodyProc . Attrs)
      (create-op*
        "func.func"
        Loc
        (append
          (list (list "sym_name" (string-attr SymName))
                (list "function_type"
                      (type-attr
                        (%function-type (list->vector ArgTypes)
                                        (list->vector ResultTypes)))))
          Attrs)
        '()
        '()
        (list (list ArgTypes BodyProc))))

    (define (build-lift-store Loc Arg)
      (define Value (maybe-build-expr Loc Arg))
      (cond
        ((not (value? Value))
         (error-with-loc Loc "expecting mlir value to lift: {}" Value))
        ((store-value? Value)
         (error-with-loc Loc "value is already a store")))
      (result
        (create-op "nbdl.lift_store"
                   (loc: Loc)
                   (operands: Value)
                   (attributes:))))

    ;; An expr (e.g. visit) is lifted when it is resolved.
    (define (lift-store-aux Loc Arg)
      (if (expr? Arg)
        (%expr Loc
               (lambda (Loc Fn)
                 (%invoke-expr Arg
                   (lambda (Value)
                     (Fn (build-lift-store Loc Value))))))
        (build-lift-store Loc Arg)))

    (define-syntax lift-store
      (syntax-rules ()
        ((lift-store Value)
         (lift-store-aux (syntax-source-loc Value) Value))))

    (define (build-get-parent Loc Store)
      (unless (store-value? Store)
        (error-with-loc Loc "expecting a store to get-parent (see lift-store)"))
      (result
        (create-op "nbdl.get_parent"
                   (loc: Loc)
                   (operands: Store)
                   (attributes:)
                   (result-types: (!nbdl.store)))))

    ;; Get the parent node of a store as an expr.
    (define-syntax get-parent
      (syntax-rules ()
        ((get-parent Store)
         (%expr (syntax-source-loc Store)
                (lambda (Loc Fn)
                  (%match-expr Loc Store
                    (lambda (Value)
                      (Fn (build-get-parent Loc Value)))))))))

    (define (build-get-root Loc Store)
      (unless (store-value? Store)
        (error-with-loc Loc "expecting a store to get-root (see lift-store)"))
      (result
        (create-op "nbdl.get_root"
                   (loc: Loc)
                   (operands: Store)
                   (attributes:)
                   (result-types: (!nbdl.store)))))

    ;; Get the root of the state tree of a store as an expr.
    (define-syntax get-root
      (syntax-rules ()
        ((get-root Store)
         (%expr (syntax-source-loc Store)
                (lambda (Loc Fn)
                  (%match-expr Loc Store
                    (lambda (Value)
                      (Fn (build-get-root Loc Value)))))))))

    ;; Get the static path of a store from its root as an expr.
    ;; The inference passes resolve its !nbdl.path type.
    (define-syntax get-path
      (syntax-rules ()
        ((get-path Store)
         (%expr (syntax-source-loc Store)
                (lambda (Loc Fn)
                  (%match-expr Loc Store
                    (lambda (Value)
                      (Fn (build-get-path Loc Value)))))))))

    ;; Create the get_path of Store.
    (define (build-get-path Loc Store)
      (unless (store-value? Store)
        (error-with-loc Loc "expecting a store to get-path (see lift-store)"))
      (result
        (create-op "nbdl.get_path"
                   (loc: Loc)
                   (operands: Store)
                   (attributes:)
                   (result-types: (type "!nbdl.path")))))

    (define (return-aux Loc Exprs)
      (close-previous-scope)
      (%match-results
        Exprs
        (lambda (Results)
          (create-op "nbdl.return"
                     (loc: Loc)
                     (operands: Results)
                     (attributes:)
                     (result-types:))))
      (if #f #f)) ; return undefined

    ;; Return the results (if any) from a function defined with define-fn.
    (define-syntax return
      (syntax-rules ()
        ((return)
         (return-aux (current-source-loc) '()))
        ((return Expr1 ExprN ...)
         (return-aux (syntax-source-loc Expr1)
                     (list (%single-expr Expr1) (%single-expr ExprN) ...)))))

    ;; Create a closure as an expr that returns its arguments from the
    ;; function whose body is running.
    (define (%return-closure Loc)
      (define SymName (top-level-def-sym-name %current-top-level-def))
      (%expr Loc
             (lambda (Loc Fn)
               (Fn (result
                     (create-op "nbdl.return_closure"
                                (loc: Loc)
                                (operands:)
                                (attributes:
                                  ("function" (flat-symbolref-attr SymName)))
                                (result-types: !nbdl.closure)))))))

    ;; Reject a with-return clause with a nice error message.
    (define-syntax with-return
      (syntax-rules ()
        ((with-return Form ...)
         (error-with-loc (syntax-source-loc)
           "unexpected with-return"))))

    ;; Match stores via a let* like syntax.
    ;; Optionally, append a type constraint via `:` indentifier.
    ;; For example,
    ;;   (match-params ((V1 Expr1)
    ;;                  (V2 : Type Expr2))
    ;;     Body ...)
    (define-syntax match-params
      (syntax-rules (:)
        ((match-params () Body ...)
         (begin Body ...))
        ((match-params ((V : T Expr) Rest ...) Body ...)
         (match Expr
           (T => (lambda (V) (match-params (Rest ...) Body ...)))))
        ((match-params ((V Expr) Rest ...) Body ...)
         (match Expr
           (else => (lambda (V) (match-params (Rest ...) Body ...)))))))

    ;; Write the translated c++ of a named-fn, a named-struct or the op
    ;; named Name in Module (default: the current module) to stdout.
    (define (write-cpp Name . Module)
      (define Op
        (cond
          ((named-fn? Name)
            (named-fn-op Name))
          ((named-struct? Name)
            (named-struct-op Name))
         (else (module-lookup (if (null? Module) (%main-module) (car Module))
                              Name))))
      (translate-cpp Op)
      (newline))

    ;; Map a mlir.type to a !nbdl.cpp type with a canonical
    ;; C++ typename or #f if the type is not mappable to C++.
    (define (type->cpp T)
      (nbdl_spec_type_to_cpp_type T current-schir-clang))

    (define (dump-op name)
      (define Op
        (module-lookup (%main-module) name))
      (dump Op)
      (newline))

    (define (dump-nbdl-module)
      (dump (%main-module)))

    ;; Write the Module (ie as returned by finalize-module)
    ;; or the module of the current definitions.
    (define (write-nbdl-module . Module)
      (write (if (null? Module) (%main-module) (car Module)))
      (newline))

    ;; Track the exported names as (Name . Loc).
    (define export-cpp-names '())
    (define export-c-names '())
    (define export-c-internal-names '())
    (define export-shader-names '())

    ;; Return true if Name is exported as Kind
    ;; ('cpp, 'c, 'c-internal, or 'shader.)
    (define (exported-as? Name Kind)
      (and (assq Name (case Kind
                        ((cpp) export-cpp-names)
                        ((c) export-c-names)
                        ((c-internal) export-c-internal-names)
                        ((shader) export-shader-names)
                        (else (error "unknown export kind: {}" Kind))))
           #t))

    ;; Create an entry of the exported names from a symbol or string Name.
    (define (%export-name Name Loc)
      (cons (%name->symbol Name) Loc))

    ;; Create the entries of exported Names at the source location Loc.
    (define (%export-names Names Loc)
      (map (lambda (Name) (%export-name Name Loc)) Names))

    ;; Export Names to C++.
    (define (export-cpp* . Names)
      (%export-cpp (%export-names Names (current-source-loc))))

    ;; Add Exports to the names of export-cpp.
    (define (%export-cpp Exports)
      (set! export-cpp-names (append export-cpp-names Exports)))

    ;; Export Names to C.
    (define (export-c* . Names)
      (%export-c (%export-names Names (current-source-loc))))

    ;; Add Exports to the names of export-c.
    (define (%export-c Exports)
      (set! export-c-names (append export-c-names Exports)))

    ;; Export Names to the LLVM module without exposing declarations to C++.
    (define (export-c-internal* . Names)
      (%export-c-internal (%export-names Names (current-source-loc))))

    ;; Add Exports to the names of export-c-internal.
    (define (%export-c-internal Exports)
      (set! export-c-internal-names (append export-c-internal-names Exports)))

    ;; Export Names to the backend registered via
    ;; register-shader-backend (e.g. by (nbdl spec spirv).)
    (define (export-shader* . Names)
      (%export-shader (%export-names Names (current-source-loc))))

    ;; Add Exports to the names of export-shader.
    (define (%export-shader Exports)
      (set! export-shader-names (append export-shader-names Exports)))

    (define-syntax export-cpp
      (syntax-rules ()
        ((export-cpp Name ...)
         (%export-cpp
           (list (%export-name 'Name (syntax-source-loc Name)) ...)))))

    (define-syntax export-c
      (syntax-rules ()
        ((export-c Name ...)
         (%export-c
           (list (%export-name 'Name (syntax-source-loc Name)) ...)))))

    (define-syntax export-c-internal
      (syntax-rules ()
        ((export-c-internal Name ...)
         (%export-c-internal
           (list (%export-name 'Name (syntax-source-loc Name)) ...)))))

    (define-syntax export-shader
      (syntax-rules ()
        ((export-shader Name ...)
         (%export-shader
           (list (%export-name 'Name (syntax-source-loc Name)) ...)))))

    ;; Denote the library whose body is running.
    ;; Op is the module that was loaded for it or #f if it is being built.
    (define-record-type <library>
      (%make-library Name MangledName Namespace Exports Op Restore)
      library?
      (Name %library-name)
      (MangledName %library-mangled-name)
      (Namespace %library-namespace %set-library-namespace!)
      ;; Store the exported names as (InternalName . ExternalName).
      (Exports %library-exports %set-library-exports!)
      (Op %library-op %set-library-op!)
      ;; Store a thunk that restores the enclosing definitions.
      (Restore %library-restore))

    ;; Store the library whose body is running or #f.
    (define %library #f)

    ;; Store the libraries that were built or loaded.
    (define %libraries '())

    ;; Store the loaded libraries that are not declared in C++.
    (define %undeclared-libraries '())

    ;; Return a library that exports Name or #f.
    (define (%exporting-library Name)
      (define (Exports? Library)
        (any (lambda (Export) (eq? (cdr Export) Name))
             (%library-exports Library)))
      (let ((Libraries (%filter Exports? %libraries)))
        (and (pair? Libraries) (car Libraries))))

    ;; Raise an error at Loc if the current definitions cannot use Def.
    ;; Require a library to use only its own definitions and those in the
    ;; modules of other libraries.
    (define (%check-library-use Loc Def)
      (define Library (%top-level-def-library Def))
      (cond
        ((eq? Library %library) #t)
        ((not %library)
         (error-with-loc
           Loc "definition of a library may only be used by a library: {}"
           (top-level-def-name Def)))
        ((not Library)
         (error-with-loc
           Loc "library uses a definition that is not in a library: {}"
           (top-level-def-name Def)))
        ((not (%library-op Library))
         (error-with-loc Loc "library is not built because of an error: {}"
                         (%library-name Library)))
        ((null? (module-lookup (%library-op Library)
                               (top-level-def-sym-name Def)))
         (error-with-loc
           Loc "definition is not exported by the library {}: {}"
           (%library-name Library) (top-level-def-name Def)))))

    ;; Store the name of the library that define-nbdl-library is building
    ;; or #f.
    (define %building-library-name #f)

    ;; Store the built library until its files are saved.
    (define %built-library #f)

    ;; Return a thunk that restores the current definitions and exports.
    (define (%save-definitions)
      (define Library %library)
      (define MainModule main-module)
      (define Defs %top-level-defs)
      (define CppNames export-cpp-names)
      (define CNames export-c-names)
      (define CInternalNames export-c-internal-names)
      (define ShaderNames export-shader-names)
      (define WriteLower? %write-lower-module?)
      (lambda ()
        (set! %library Library)
        (set! main-module MainModule)
        (set! %top-level-defs Defs)
        (set! export-cpp-names CppNames)
        (set! export-c-names CNames)
        (set! export-c-internal-names CInternalNames)
        (set! export-shader-names ShaderNames)
        (set! %write-lower-module? WriteLower?)))

    ;; Get the attributes of a definition with internal linkage.
    (define (%internal-linkage-attrs)
      (list (list "sym_visibility" (string-attr "private"))))

    ;; Get the attributes that say how the function Name is exported to
    ;; other translation units.
    ;; Give it internal linkage unless a library exports it.
    (define (%linkage-attrs Name)
      (cond
        ((not %library) (%internal-linkage-attrs))
        ((exported-as? Name 'cpp) (list (list "nbdl.export_cpp" (unit-attr))))
        ((exported-as? Name 'c) (list (list "nbdl.export_c" (unit-attr))))
        (else (%internal-linkage-attrs))))

    ;; Get the attributes that say how a struct or alias is exported to
    ;; other translation units.
    ;; Give it internal linkage unless a library defines it.
    (define (%struct-linkage-attrs)
      (if %library '() (%internal-linkage-attrs)))

    ;; Start the body of the library Name.
    ;; Load its module unless it is being built.
    (define (%begin-library Name)
      (define MangledName (%mangle-library '_NBDL Name))
      (define Restore (%save-definitions))
      (define Op
        (if (equal? Name %building-library-name)
          #f
          (or (load-prebuilt-module MangledName)
              (error "module of the library is not built: {}" Name))))
      (%reset-module)
      (set! main-module Op)
      (set! %library
        (%make-library Name MangledName MangledName '() Op Restore)))

    ;; Get the mangled name of a library as a string.
    (define (%mangle-library Prefix Name)
      (string-append (mangle-module Prefix Name)))

    ;; Set the C++ namespace of the library whose body is running.
    (define (%set-namespace Loc Name)
      (unless (equal? (%library-namespace %library)
                      (%library-mangled-name %library))
        (error-with-loc Loc "library has more than one namespace"))
      (%set-library-namespace! %library (symbol->string Name)))

    ;; Add export specs to the exports of the library.
    (define (%add-library-exports Specs)
      (%set-library-exports! %library
        (append
          (%library-exports %library)
          (map (lambda (Spec)
                 ;; Take (rename Internal External) or a name.
                 (if (pair? Spec)
                   (cons (cadr Spec) (caddr Spec))
                   (cons Spec Spec)))
               Specs))))

    ;; Finish the body of a library.
    (define (%end-library)
      (define Library %library)
      (if (%library-op Library)
        (%resolve-library-defs Library)
        (%finalize-library Library))
      ((%library-restore Library)))

    ;; Set the op of each definition to the one in the loaded module.
    ;; Leave out a definition that is not in the module.
    (define (%resolve-library-defs Library)
      (for-each
        (lambda (Def)
          (define SymName (top-level-def-sym-name Def))
          (define Op (module-lookup (%library-op Library) SymName))
          (%set-top-level-def-sym-name! Def SymName)
          (unless (null? Op)
            (%set-top-level-def-op! Def Op)))
        %top-level-defs)
      (set! %libraries (cons Library %libraries))
      (set! %undeclared-libraries (cons Library %undeclared-libraries)))

    ;; Call Thunk with the C++ namespace of Library open.
    (define (%with-library-namespace Library Thunk)
      (define (WriteCpp Str)
        (write-lexer (current-source-loc) Str))
      (WriteCpp (string-append "namespace " (%library-namespace Library)
                               " {"))
      (flush-tokens)
      (guard (E (else (WriteCpp "}") (raise E)))
        (Thunk))
      (WriteCpp "}")
      (flush-tokens))

    ;; Define the structs and declare the functions of each loaded library
    ;; in C++ once.
    (define (%declare-libraries)
      (define Libraries (reverse %undeclared-libraries))
      (set! %undeclared-libraries '())
      (for-each
        (lambda (Library)
          (define Op (%library-op Library))
          (%with-library-namespace Library
            (lambda ()
              (for-each (emit-cpp Op declare-cpp) (struct-ops Op #t))
              (for-each (emit-cpp Op translate-cpp) (struct-ops Op #t))
              (for-each (emit-cpp Op declare-cpp)
                        (external-fns Op "nbdl.export_cpp"))
              (for-each (emit-cpp Op define-llvm-wrapper)
                        (external-fns Op "nbdl.export_c")))))
        Libraries))

    ;; Finalize the definitions of a library in its C++ namespace and
    ;; create the module for other translation units.
    (define (%finalize-library Library)
      (define (Exported? Def)
        (and (assq (top-level-def-name Def) (%library-exports Library))
             (not (eq? (top-level-def-kind Def) 'match-fn-wrapper))))
      (%declare-libraries)
      (%with-library-namespace Library
        (lambda ()
          (%finalize-module
            (lambda (Module Defs)
              (%set-library-op! Library
                (create-library-module Module
                                       (%filter-ops Defs Exported?)))))))
      (set! %libraries (cons Library %libraries))
      (set! %built-library Library))

    ;; Run the body of the library Name and save its prebuilt files.
    (define (%build-library Loc Name)
      (define MangledName (%mangle-library '_SCHIR Name))
      (unless (translation-unit-scope?)
        (error-with-loc Loc
          "define-nbdl-library must be at translation unit scope"))
      (unless (eq? prebuilt-module-writable? #t)
        (error-with-loc Loc
          "define-nbdl-library requires a prebuilt module path"))
      (let ((Restore (%save-definitions)))
        (dynamic-wind
          (lambda () (set! %building-library-name Name))
          (lambda () (load_module (string->symbol MangledName)))
          (lambda ()
            (set! %building-library-name #f)
            (Restore))))
      (save-prebuilt-module (%library-mangled-name %built-library)
                            (%library-op %built-library))
      (save-prebuilt-module MangledName)
      (set! %built-library #f))

    ;; Define a library of nbdl definitions that other translation units can
    ;; import. Take import, export, begin and the following declarations:
    ;;   (namespace Name) sets the C++ namespace of the definitions.
    ;;   (export-cpp Name ...), (export-c Name ...),
    ;;   (export-c-internal Name ...) and (export-shader Name ...)
    ;; Finalize the module at the end of the body.
    (define-syntax define-nbdl-library
      (syntax-rules ()
        ((define-nbdl-library Name Decl ...)
         (%define-library Name ((%library-decl "begin" Name)) Decl ...))))

    ;; Collect the declarations of define-library in the first list.
    ;; Wrap each one that it does not have with %library-decl.
    (define-syntax %define-library
      (syntax-rules (namespace import begin export)
        ((%define-library Name (Decl ...))
         (begin
           (define-library Name
             Decl ...
             (%library-decl "end"))
           (%build-library (syntax-source-loc Name) 'Name)))
        ;; Move the namespace before the definitions.
        ((%define-library Name (Begin Decl ...) (namespace Arg ...) Rest ...)
         (%define-library Name
           (Begin (%library-decl (namespace Arg ...)) Decl ...)
           Rest ...))
        ((%define-library Name (Decl ...) (import Arg ...) Rest ...)
         (%define-library Name (Decl ... (import Arg ...)) Rest ...))
        ((%define-library Name (Decl ...) (begin Arg ...) Rest ...)
         (%define-library Name (Decl ... (begin Arg ...)) Rest ...))
        ((%define-library Name (Decl ...) (export Arg ...) Rest ...)
         (%define-library Name
           (Decl ... (export Arg ...) (%library-decl (export Arg ...)))
           Rest ...))
        ((%define-library Name (Decl ...) Other Rest ...)
         (%define-library Name (Decl ... (%library-decl Other)) Rest ...))))

    ;; Expand a declaration that define-library does not have.
    ;; Export this since define-library looks it up where it is used.
    (define-syntax %library-decl
      (syntax-rules (namespace export export-cpp export-c export-c-internal
                     export-shader)
        ((%library-decl "begin" Name)
         (begin (%begin-library 'Name)))
        ((%library-decl "end")
         (begin (%end-library)))
        ((%library-decl (namespace Name))
         (begin (%set-namespace (syntax-source-loc Name) 'Name)))
        ((%library-decl (export Spec ...))
         (begin
           (%add-library-exports '(Spec ...))))
        ((%library-decl (export-cpp Name ...))
         (begin (export-cpp Name ...)))
        ((%library-decl (export-c Name ...))
         (begin (export-c Name ...)))
        ((%library-decl (export-c-internal Name ...))
         (begin (export-c-internal Name ...)))
        ((%library-decl (export-shader Name ...))
         (begin (export-shader Name ...)))))

    (define (run-pass-nbdl-flatten)
      (nbdl_run_flatten_pass
        (%main-module) current-schir-clang))

    ;; Pass pipeline strings for the inference stage
    ;; (in order of registration.)
    (define %inference-passes '())

    ;; Register a pass pipeline (string) to be run with the flatten pass
    ;; until a fixed point is reached. This allows the types of values
    ;; from other dialects to be inferred by their own passes.
    (define (register-inference-pass Pipeline)
      (unless (string? Pipeline)
        (error "expecting pass pipeline string: {}" Pipeline))
      (unless (member Pipeline %inference-passes)
        (set! %inference-passes
          (append %inference-passes (list Pipeline)))))

    ;; Pass pipeline strings for the lowering stage.
    ;; (in order of registration.)
    (define %lowering-passes '())

    ;; Register a pass pipeline (string) to lower the operations of other
    ;; dialects to dialects that nbdl-to-llvm and nbdl-to-spirv can lower.
    (define (register-lowering-pass Pipeline)
      (unless (string? Pipeline)
        (error "expecting pass pipeline string: {}" Pipeline))
      (unless (member Pipeline %lowering-passes)
        (set! %lowering-passes
          (append %lowering-passes (list Pipeline)))))

    ;; Run the flatten pass and the registered inference passes
    ;; on the Module or the module of the current definitions.
    ;; It is an error if the result type of any function is not inferred.
    (define (run-inference-passes . Module)
      (apply nbdl_run_inference_passes
             (if (null? Module) (%main-module) (car Module))
             current-schir-clang %inference-passes))

  ) ; end of... begin
  (export
    make-path-spec
    path-spec?
    path-spec-root
    path-spec-nodes
    path-spec-loc
    tag
    tag-type?
    member-name-literal?
    member-name-type
    define-struct
    define-member
    distinct-member-name
    define-alias
    store-compose
    construct
    get
    match
    match-cond
    match-each
    match-if
    define-match-fn
    match-fn
    extract
    define-fn
    lift-store
    get-parent
    get-root
    listen
    notify
    get-path
    match-path
    return
    with-return
    register-inference-pass
    register-lowering-pass
    match-params
    visit
    mut!
    assign!
    sfinae-visit
    noop
    export-cpp
    export-c
    export-c-internal
    export-shader
    export-cpp*
    export-c*
    export-c-internal*
    export-shader*
    make-fn
    make-match-fn
    make-struct
    make-stable-struct
    make-alias
    finalize-module
    define-nbdl-library
    %library-decl
    write-lower-module

    ;; Reexport some base stuff
    begin
    export
    define
    for-each
    define-syntax
    error
    syntax-rules
    if
    lambda
    set!
    quote
    quasiquote
    source-loc
    type
    type->cpp
    !cpp
    &
    const&
    !variant
    !variant-holder
    !nbdl.unknown
    !auto
    dump

    ;; Stuff that should be broken out as a common details lib
    top-level-op
    make-named-fn
    named-fn-op
    write-cpp
    dump-op
    dump-nbdl-module
    write-nbdl-module
    run-pass-nbdl-flatten
    run-inference-passes

    ;; Stuff for backends (e.g. (nbdl spec spirv))
    register-shader-backend
    exported-as?
    make-uncallable
    lower-module-copy
    copy-to-module
    finalize-llvm-module
    emit-cpp
    named-struct?
    named-struct-sym-name
    struct-member-types
    mark-c-adapter
    define-llvm-wrapper
    %cpp-or-type
    %create-func
    )
)  ; end of (nbdl spec)
