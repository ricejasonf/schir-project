(import (schir builtins))

(define-library (nbdl spec spirv)
  (import (schir base)
          (schir mlir)
          (schir mlir all-passes)
          (schir clang)
          (nbdl spec))
  (begin
    (load-plugin "libNbdl.so")
    (define mark-shader-entry
      (load-builtin "nbdl_spec_mark_shader_entry"))
    (define %define-spirv-binary
      (load-builtin "nbdl_spec_define_spirv_binary"))
    (define %write-spirv-binary
      (load-builtin "nbdl_spec_write_spirv_binary"))
    (define %dynamic-memref?
      (load-builtin "nbdl_spec_is_dynamic_memref"))
    (define %memref?
      (load-builtin "nbdl_spec_is_memref"))

    (define %shader-global '%shader-global)

    ;; The builtin variables a shader-global may refer to.
    (define %shader-builtins
      '("Position" "PointSize" "FragCoord" "FragDepth" "FrontFacing"
        "VertexIndex" "InstanceIndex" "GlobalInvocationId"
        "LocalInvocationId" "LocalInvocationIndex" "WorkgroupId"
        "NumWorkgroups"))

    ;; Describe a resource or builtin variable of type T that is a parameter
    ;; or result of a shader entrypoint via one of the following where a
    ;; storage buffer has a memref type.
    ;;   (shader-global 'uniform-buffer T)
    ;;   (shader-global 'storage-buffer T)
    ;;   (shader-global 'readwrite-storage-buffer T)
    ;;   (shader-global 'builtin "Name" T)
    ;; Let a storage buffer be a struct of memrefs with a binding for
    ;; each member (in order of definition.)
    (define-syntax shader-global
      (syntax-rules ()
        ((shader-global Kind Arg ...)
         (%shader-global-aux (syntax-source-loc Kind) Kind (list Arg ...)))))

    (define (%shader-global-aux Loc Kind Args)
      (case Kind
        ((uniform-buffer storage-buffer readwrite-storage-buffer)
         (unless (eqv? (length Args) 1)
           (error-with-loc Loc "expecting (shader-global '{} T)" Kind))
         (list %shader-global Kind #f (car Args)))
        ((builtin)
         (unless (eqv? (length Args) 2)
           (error-with-loc Loc
             "expecting (shader-global 'builtin \"Name\" T)"))
         (unless (member (car Args) %shader-builtins)
           (error-with-loc Loc "unknown shader builtin: {}" (car Args)))
         (list %shader-global Kind (car Args) (cadr Args)))
        ((sampled-texture storage-texture)
         (error-with-loc Loc "TODO shader-global kind is not supported yet: {}"
                         Kind))
        (else (error-with-loc Loc "unknown shader-global kind: {}" Kind))))

    (define (shader-global? Value)
      (and (pair? Value)
           (eq? %shader-global (car Value))))

    (define (shader-global-kind Global)
      (cadr Global))

    (define (shader-global-builtin Global)
      (caddr Global))

    (define (shader-global-type Global)
      (cadr (cddr Global)))

    ;; Get the mlir type of a parameter or result of a shader entrypoint.
    (define (%shader-type T)
      (%cpp-or-type (if (shader-global? T) (shader-global-type T) T)))

    ;; Parse the stage of a shader entrypoint ("Vertex", "Fragment", or
    ;; ("Compute" X Y Z)) as (ExecutionModel LocalSize).
    (define (%parse-shader-stage Loc Stage)
      (cond
        ((equal? Stage "Vertex") (list "Vertex" #f))
        ((equal? Stage "Fragment") (list "Fragment" #f))
        ((equal? Stage "Compute")
         (error-with-loc Loc
           "compute stage requires a local size: (\"Compute\" X Y Z)"))
        ((and (pair? Stage)
              (equal? (car Stage) "Compute")
              (eqv? (length Stage) 4)
              (every (lambda (N) (and (exact-integer? N) (positive? N)))
                     (cdr Stage)))
         (list "GLCompute" (cdr Stage)))
        (else (error-with-loc Loc "unknown shader stage: {}" Stage))))

    ;; Get the storage buffer of each member of a struct of storage buffers
    ;; or #f if T is not one.
    (define (%struct-buffers Loc T)
      (and (memq (%shader-kind T) '(storage-buffer readwrite-storage-buffer))
           (named-struct? (shader-global-type T))
           (let ((Struct (shader-global-type T)))
             (map (lambda (MemberT)
                    (unless (%memref? MemberT)
                      (error-with-loc Loc
                        "storage buffer struct member is not a memref: {}"
                        (named-struct-sym-name Struct)))
                    (list %shader-global (shader-global-kind T) #f MemberT))
                  (struct-member-types Struct)))))

    ;; Replace each struct of storage buffers with its storage buffers.
    (define (%flatten-shader-types Loc Ts)
      (let Loop ((Ts Ts) (Result '()))
        (if (null? Ts)
          (reverse Result)
          (let ((Members (%struct-buffers Loc (car Ts))))
            (Loop (cdr Ts)
                  (if Members
                    (append (reverse Members) Result)
                    (cons (car Ts) Result)))))))

    ;; Group the descriptions of the storage buffers of each struct of
    ;; storage buffers in Ts as an array attribute string.
    (define (%group-shader-interface Loc Ts Descs)
      (let Loop ((Ts Ts) (Descs Descs) (Result '()))
        (if (null? Ts)
          (reverse Result)
          (let ((Members (%struct-buffers Loc (car Ts))))
            (if Members
              (let Take ((Members Members) (Descs Descs) (Group '()))
                (if (null? Members)
                  (Loop (cdr Ts) Descs
                        (cons (string-append
                                "[" (string-join (reverse Group) ", ") "]")
                              Result))
                  (Take (cdr Members) (cdr Descs) (cons (car Descs) Group))))
              (Loop (cdr Ts) (cdr Descs) (cons (car Descs) Result)))))))

    ;; Write a string as a quoted string literal.
    (define (%quote String)
      (format-string "{}" String))

    ;; Get the kind of a parameter or result type of a shader entrypoint
    ;; where a plain type is 'plain.
    (define (%shader-kind T)
      (if (shader-global? T) (shader-global-kind T) 'plain))

    ;; Count the types of a kind.
    (define (%count-kind Kind Ts)
      (let Loop ((Ts Ts) (N 0))
        (cond
          ((null? Ts) N)
          ((eq? (%shader-kind (car Ts)) Kind) (Loop (cdr Ts) (+ N 1)))
          (else (Loop (cdr Ts) N)))))

    ;; Determine if a type is a storage buffer with a dynamic size which
    ;; has its length in the uniform buffer of lengths of its entrypoint.
    (define (%runtime-sized? T)
      (and (memq (%shader-kind T) '(storage-buffer readwrite-storage-buffer))
           (%dynamic-memref? (%shader-type T))))

    ;; Count the runtime-sized storage buffers of a kind.
    (define (%count-runtime-sized Kind Ts)
      (let Loop ((Ts Ts) (N 0))
        (cond
          ((null? Ts) N)
          ((and (eq? (%shader-kind (car Ts)) Kind) (%runtime-sized? (car Ts)))
           (Loop (cdr Ts) (+ N 1)))
          (else (Loop (cdr Ts) N)))))

    ;; Get the member of the uniform buffer of lengths of a runtime-sized
    ;; storage buffer where read-only buffers precede read-write buffers
    ;; and each is in order of binding.
    (define (%length-member T Prev AllTs)
      (if (eq? (%shader-kind T) 'storage-buffer)
        (%count-runtime-sized 'storage-buffer Prev)
        (+ (%count-runtime-sized 'storage-buffer AllTs)
           (%count-runtime-sized 'readwrite-storage-buffer Prev))))

    ;; Get the mask of the bindings of a storage buffer kind that are
    ;; runtime-sized.
    (define (%length-mask Kind Ts)
      (let Loop ((Ts Ts) (Bit 1) (Mask 0))
        (cond
          ((null? Ts) Mask)
          ((eq? (%shader-kind (car Ts)) Kind)
           (Loop (cdr Ts) (* Bit 2)
                 (if (%runtime-sized? (car Ts)) (+ Mask Bit) Mask)))
          (else (Loop (cdr Ts) Bit Mask)))))

    ;; Get the binding of the uniform buffer of lengths of an entrypoint
    ;; (after its uniform buffers) or #f if it has no runtime-sized
    ;; storage buffers.
    (define (%length-binding ArgTs)
      (and (or (> (%count-runtime-sized 'storage-buffer ArgTs) 0)
               (> (%count-runtime-sized 'readwrite-storage-buffer ArgTs) 0))
           (%count-kind 'uniform-buffer ArgTs)))

    ;; Get the descriptor set of a resource kind in the SDL3 layout.
    (define (%descriptor-set Model Kind)
      (cond
        ((equal? Model "Vertex") (if (eq? Kind 'uniform-buffer) 1 0))
        ((equal? Model "Fragment") (if (eq? Kind 'uniform-buffer) 3 2))
        ((eq? Kind 'uniform-buffer) 2)
        ((eq? Kind 'readwrite-storage-buffer) 1)
        (else 0)))

    ;; Describe the variable of each parameter (or result) type of a shader
    ;; entrypoint as a dictionary attribute string where a plain type is
    ;; at a Location and a resource has its set and binding in the SDL3
    ;; layout.
    (define (%shader-interface Loc Name Model Ts Input?)
      (define StorageClass (if Input? "Input" "Output"))
      (define AllTs Ts)
      (let Loop ((Ts Ts) (Prev '()) (Result '()))
        (if (null? Ts)
          (reverse Result)
          (let ()
            (define T (car Ts))
            (define Kind (%shader-kind T))
            (define Index (number->string (%count-kind Kind Prev)))
            (when (eqv? (%shader-type T) !nbdl.unknown)
              (error-with-loc Loc
                "shader entrypoint types cannot be !nbdl.unknown: {}" Name))
            (Loop
              (cdr Ts)
              (cons T Prev)
              (cons
                (cond
                  ((eq? Kind 'plain)
                   (string-append
                     "{storage_class = " (%quote StorageClass)
                     ", location = " Index " : i32}"))
                  ((eq? Kind 'builtin)
                   (string-append
                     "{storage_class = " (%quote StorageClass)
                     ", built_in = " (%quote (shader-global-builtin T)) "}"))
                  ((not Input?)
                   (error-with-loc Loc
                     "shader entrypoint cannot return a {}: {}" Kind Name))
                  ((and (eq? Kind 'readwrite-storage-buffer)
                        (not (equal? Model "GLCompute")))
                   (error-with-loc Loc
                     "readwrite-storage-buffer requires a compute stage: {}"
                     Name))
                  (else
                   (string-append
                     "{storage_class = "
                     (if (eq? Kind 'uniform-buffer)
                       "\"Uniform\""
                       "\"StorageBuffer\"")
                     ", descriptor_set = "
                     (number->string (%descriptor-set Model Kind))
                     " : i32, binding = " Index " : i32"
                     (if (eq? Kind 'storage-buffer) ", non_writable" "")
                     (if (%runtime-sized? T)
                       (string-append
                         ", length = "
                         (number->string (%length-member T Prev AllTs))
                         " : i32")
                       "")
                     "}")))
                Result))))))

    ;; Track the shader entrypoints as (FuncOp Attr Row).
    (define %shader-entries '())

    ;; Get the entry point attribute of a FuncOp or #f.
    (define (%shader-entry-attr ShaderEntries FuncOp)
      (let ((Entry (assq FuncOp ShaderEntries)))
        (and Entry (cadr Entry))))

    ;; Write the initializer of a nbdl::shader_entry.
    (define (%shader-entry-row Name Model LocalSize ArgTs)
      (define (Count Kind)
        (number->string (%count-kind Kind ArgTs)))
      (define LengthBinding (%length-binding ArgTs))
      (string-append
        "{" (%quote (symbol->string Name)) ", ::nbdl::shader_stage::"
        (cond
          ((equal? Model "Vertex") "vertex")
          ((equal? Model "Fragment") "fragment")
          (else "compute"))
        ", 0, 0, " (Count 'storage-buffer) ", 0, "
        (Count 'readwrite-storage-buffer) ", "
        (number->string (+ (%count-kind 'uniform-buffer ArgTs)
                           (if LengthBinding 1 0)))
        ", {"
        (string-join (map number->string (or LocalSize '(0 0 0))) ", ")
        "}, " (if LengthBinding (number->string LengthBinding) "-1") ", "
        (number->string (%length-mask 'storage-buffer ArgTs)) ", "
        (number->string (%length-mask 'readwrite-storage-buffer ArgTs))
        "}"))

    ;; Get the attribute that describes the entry point of a shader
    ;; entrypoint and its row of the C++ table of entry points as
    ;; (Attr Row).
    (define (%shader-entry Loc Name Model LocalSize ArgTs RetTs)
      (define FlatArgTs (%flatten-shader-types Loc ArgTs))
      (define Inputs
        (%group-shader-interface
          Loc ArgTs (%shader-interface Loc Name Model FlatArgTs #t)))
      (define Outputs (%shader-interface Loc Name Model RetTs #f))
      (define LengthBinding (%length-binding FlatArgTs))
      (define EntryAttr
        (attr (string-append
                "{name = " (%quote (symbol->string Name))
                ", execution_model = " (%quote Model) ", "
                (if LocalSize
                  (string-append
                    "local_size = array<i32: "
                    (string-join (map number->string LocalSize) ", ")
                    ">, ")
                  "")
                (if LengthBinding
                  (string-append
                    "length_buffer = {descriptor_set = "
                    (number->string (%descriptor-set Model 'uniform-buffer))
                    " : i32, binding = " (number->string LengthBinding)
                    " : i32}, ")
                  "")
                "inputs = [" (string-join Inputs ", ")
                "], outputs = [" (string-join Outputs ", ") "]}")))
      (list EntryAttr (%shader-entry-row Name Model LocalSize FlatArgTs)))

    ;; Define the func.func of a shader entrypoint whose body calls BodyProc
    ;; with its parameters, and record its entry point when finalize-module
    ;; creates it.
    ;; Call ArgTypesProc and ResultTypesProc in finalize-module to get its
    ;; types.
    (define (%define-shader-entrypoint Loc Name Stage ArgTypesProc
                                       ResultTypesProc BodyProc)
      (top-level-op
        Loc
        Name
        'fn
        (lambda (SymName)
          (%check-shader-exports Loc Name)
          ;; Describe the entry point once the structs it uses exist.
          (let* ((ModelAndLocalSize (%parse-shader-stage Loc Stage))
                 (Model (car ModelAndLocalSize))
                 (LocalSize (cadr ModelAndLocalSize))
                 (ArgTs (ArgTypesProc))
                 (RetTs (ResultTypesProc))
                 (Entry (%shader-entry Loc Name Model LocalSize ArgTs RetTs))
                 (FuncOp (%create-func Loc SymName
                                       (map %shader-type ArgTs)
                                       (map %shader-type RetTs)
                                       BodyProc)))
            (set! %shader-entries (cons (cons FuncOp Entry) %shader-entries))
            FuncOp)))
      (make-uncallable "shader entrypoint cannot be called: {}" Name))

    ;; Raise an error unless Name is exported to a shader only.
    (define (%check-shader-exports Loc Name)
      (when (or (exported-as? Name 'cpp)
                (exported-as? Name 'c)
                (exported-as? Name 'c-internal))
        (error-with-loc Loc
          "shader entrypoint cannot be exported to C or C++: {}" Name))
      (unless (exported-as? Name 'shader)
        (error-with-loc Loc
          "shader entrypoint is not exported via export-shader: {}" Name)))

    ;; Define the entry point of a shader with the same typed syntax as
    ;; define-fn where Stage is "Vertex", "Fragment", or ("Compute" X Y Z).
    ;; A parameter (or result) type is a plain type for a stage input (or
    ;; output) or a shader-global for a resource or builtin variable.
    (define-syntax define-shader-entrypoint
      (syntax-rules (: ->)
        ((define-shader-entrypoint Name Stage ((Arg : ArgT) ...) -> (RetT ...)
           Body1 BodyN ...)
         (define Name
           (%define-shader-entrypoint
             (syntax-source-loc Name)
             'Name
             'Stage
             (lambda () (list ArgT ...))
             (lambda () (list RetT ...))
             (lambda (Arg ...) Body1 BodyN ...))))))

    ;; Track the SPIRV binary exported via export-spirv-binary as (Name Loc)
    ;; or #f.
    (define %spirv-binary #f)

    ;; Export the SPIRV binary of the functions exported via export-shader
    ;; as a C function Name_get_program that returns its words as a
    ;; nbdl::memref<std::int32_t, 1> and a C++ table Name_entries of
    ;; nbdl::shader_entry for each entry point.
    (define-syntax export-spirv-binary
      (syntax-rules ()
        ((export-spirv-binary Name)
         (%export-spirv-binary (syntax-source-loc Name) 'Name))))

    (define (%export-spirv-binary Loc Name)
      (when %spirv-binary
        (error-with-loc Loc "spirv binary is already exported: {}"
                        (car %spirv-binary)))
      (set! %spirv-binary (list Name Loc)))

    (define %write-spirv-module? #f)
    (define %spirv-binary-path #f)

    ;; Write the module of functions lowered to SPIRV by finalize-module
    ;; (for debugging and testing.)
    (define (write-spirv-module)
      (set! %write-spirv-module? #t))

    ;; Write the SPIRV binary of finalize-module to a file
    ;; (for debugging and testing.)
    (define (write-spirv-binary Path)
      (unless (string? Path)
        (error "expecting path string: {}" Path))
      (set! %spirv-binary-path Path))

    ;; Copy the lower-module copy of each FuncOp into a new module and
    ;; mark each shader entrypoint to have an entry point created by
    ;; nbdl-to-spirv.
    (define (%lower-to-spirv ShaderOps ShaderEntries)
      (define SPIRVModule (create-top-module "nbdl_spec_spirv_module"))
      (let Loop ((Ops ShaderOps))
        (unless (null? Ops)
          (let ((Copy (copy-to-module SPIRVModule
                                      (lower-module-copy (car Ops))))
                (EntryAttr (%shader-entry-attr ShaderEntries (car Ops))))
            (when EntryAttr
              (mark-shader-entry Copy EntryAttr)))
          (Loop (cdr Ops))))
      SPIRVModule)

    ;; Define the function that returns the SPIRV binary and write its
    ;; C++ wrapper and table of entry points.
    (define (%finalize-spirv-binary Module SPIRVModule SPIRVBinary
                                    ShaderOps ShaderEntries)
      (define Name (car SPIRVBinary))
      (define Loc (cadr SPIRVBinary))
      (define Rows
        (let Loop ((Rest ShaderOps) (Result '()))
          (if (null? Rest)
            (reverse Result)
            (let ((Entry (assq (car Rest) ShaderEntries)))
              (Loop (cdr Rest)
                    (if Entry (cons (caddr Entry) Result) Result))))))
      (let ((FuncOp (%define-spirv-binary SPIRVModule (finalize-llvm-module)
                                          (string-append
                                            (namespace-prefix Name)
                                            "_get_program")
                                          Loc)))
        (mark-c-adapter FuncOp)
        ((emit-cpp Module define-llvm-wrapper) FuncOp)
        (write-lexer
          (string-append
            "[[maybe_unused]] constexpr ::std::array<::nbdl::shader_entry, "
            (number->string (length Rows)) "> "
            (symbol->string Name) "_entries = {{"
            (string-join Rows ", ") "}};"))
        (flush-tokens)))

    ;; Save and reset the state of the module being finalized, where
    ;; ShaderFns? is whether it has functions exported via export-shader,
    ;; and return the procedure that lowers them to SPIRV.
    (define (%begin-finalize ShaderFns?)
      (define SPIRVBinary %spirv-binary)
      (define WriteSPIRV? %write-spirv-module?)
      (define SPIRVBinaryPath %spirv-binary-path)
      (set! %shader-entries '())
      (set! %spirv-binary #f)
      (set! %write-spirv-module? #f)
      (set! %spirv-binary-path #f)
      (when (and SPIRVBinary (not ShaderFns?))
        (error-with-loc (cadr SPIRVBinary)
          "spirv binary has no functions exported via export-shader: {}"
          (car SPIRVBinary)))
      (lambda (Module ShaderOps)
        (define ShaderEntries %shader-entries)
        (set! %shader-entries '())
        (unless (null? ShaderOps)
          (let ((SPIRVModule (%lower-to-spirv ShaderOps ShaderEntries)))
            (run-passes SPIRVModule "nbdl-to-spirv")
            (when WriteSPIRV?
              (write SPIRVModule)
              (newline))
            (when SPIRVBinaryPath
              (%write-spirv-binary SPIRVModule SPIRVBinaryPath))
            ;; Lower the SPIRV binary to LLVM with the other functions.
            (when SPIRVBinary
              (%finalize-spirv-binary Module SPIRVModule SPIRVBinary
                                      ShaderOps ShaderEntries))))))

    (register-shader-backend %begin-finalize)

    ) ; end of... begin
  (export
    define-shader-entrypoint
    shader-global
    export-spirv-binary
    write-spirv-module
    write-spirv-binary
    )
)  ; end of (nbdl spec spirv)
