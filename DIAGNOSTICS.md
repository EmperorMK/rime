# Diagnostic codes

Every code the compiler can emit. Regenerate with `python3 tools/gen_diagnostics.py`
after changing a diagnostic; do not edit by hand.

Ranges: E00xx lexical, E01xx syntax, E02xx types, E03xx semantics, E04xx ownership,
E05xx backend, E06xx modules, W0xxx warnings. `rime explain <CODE>` prints one entry.

## lexical errors

- `E0001` — unterminated block comment

- `E0002` — unterminated string literal

- `E0003` — unterminated char literal; unterminated or multi-character literal

## syntax and declaration form

- `E0100` — expected 'pkg' in 'pub(pkg)'

- `E0101` — expected integer literal array length; array length must be a decimal integer literal; array length is too large; tuple types are not yet supported

- `E0104` — expected function name

- `E0105` — expected parameter name

- `E0106` — expected struct name

- `E0107` — expected field name

- `E0108` — expected enum name

- `E0109` — expected variant name

- `E0110` — expected const name

- `E0111` — expected variable name; expected loop variable name; expected range start expression before '..'; expected range end expression after '..'; chained ranges are not supported

- `E0112` — expected struct field name

- `E0114` — expected field, method, or variant name after '.'

- `E0120` — expected generic type parameter name

- `E0121` — expected trait bound name after ':'

- `E0122` — unknown visibility '; 'use' cannot take modifiers or attributes; extern functions cannot be 'comptime', 'unsafe', or 'async'; expected 'fn' after modifier/attribute

- `E0123` — expected trait name

- `E0124` — expected 'fn' method signature in trait

- `E0125` — expected trait name after 'impl'

- `E0126` — expected 'for' in impl block ('impl Trait for Type')

- `E0127` — expected target type name after 'for'

- `E0128` — expected 'fn' method definition in impl block

- `E0129` — expected variant name after '.' in pattern

- `E0131` — expected attribute name after '@'

- `E0132` — unknown attribute '@

- `E0133` — expected string literal after '@c_include'; expected region name after 'region'

- `E0134` — duplicate '@c_name' attribute; expected string literal after '@c_name'; expected scope name after 'scope'

- `E0135` — '@c_name' can only be applied to a struct declaration; '@c_name' cannot be used on generic struct '

- `E0136` — '@c_name' requires a non-empty C type name

- `E0140` — expected module path after 'use'

- `E0141` — expected imported name in 'use' list; expected identifier after '.' in module path

- `E0142` — expected ABI string after 'extern' (only \"C\" is supported); expected 'fn' after extern \"C\"

- `E0143` — unsupported extern ABI '

- `E0144` — extern \"C\" function '

- `E0145` — struct '

- `E0150` — nesting too deep (limit 512)

## type checking

- `E0201` — unknown generic type '; unknown type '

- `E0202` — duplicate type '

- `E0203` — duplicate field '

- `E0204` — duplicate variant '

- `E0205` — duplicate generic function '; duplicate function '

- `E0206` — duplicate const '

- `E0207` — extern \"C\" function '

- `E0211` — const '

- `E0220` — type mismatch: expected '

- `E0221` — return type mismatch: expected '

- `E0222` — 'if' condition must be bool, found '

- `E0223` — 'while' condition must be bool, found '

- `E0224` — 'break' outside of loop

- `E0225` — 'continue' outside of loop

- `E0230` — unsupported call target

- `E0231` — '; 'read_line' expects no arguments; 'read_all' expects no arguments; 'file_open' expects 2 arguments (path, mode); 'tcp_connect' expects 2 arguments (host, port); 'tcp_listen' expects 2 arguments (host, port); 'udp_bind' expects 2 arguments (host, port); 'udp_connect' expects 2 arguments (host, port); 'tls_listen' expects 4 arguments (host, port, cert_path, key_path); 'string_new' expects no arguments; 'string_from' expects 1 argument; 'to_cstr' expects 1 argument; 'cstr_to_str' expects 1 argument

- `E0232` — module '; undefined function '

- `E0233` — method '; function '

- `E0234` — parameter '

- `E0235` — cannot call 'inout self' method on immutable place: ; cannot pass immutable place as 'inout': 

- `E0236` — unexpected 'inout' for non-inout parameter '

- `E0237` — argument type mismatch: expected '; argument type mismatch for '; variant payload mismatch: expected '; region write type mismatch: expected '; channel send type mismatch: expected '; '

- `E0238` — main expects 0 parameters or a single 'Args' parameter

- `E0240` — undefined identifier '

- `E0241` — unary '-' requires numeric operand

- `E0242` — unary '!' requires bool operand

- `E0243` — unary '~' requires integer operand

- `E0244` — cannot assign: 

- `E0245` — assignment type mismatch: expected '

- `E0246` — binary operand type mismatch: '; array element type mismatch: '

- `E0250` — enum '

- `E0251` — struct '

- `E0252` — type '

- `E0253` — unknown struct type '

- `E0254` — struct '

- `E0255` — field '

- `E0256` — missing field '

- `E0257` — cannot index type '

- `E0258` — index must be i64, got '; array index must be i64, got '; Vec index must be i64, got '

- `E0259` — cannot infer element type for an empty array literal

- `E0260` — invalid cast from '

- `E0261` — ownership mode modifier is only valid on function call arguments

## semantic analysis

- `E0300` — array element type cannot be '()'; Option<T> expects exactly 1 type argument; Result<T, E> expects exactly 2 type arguments; Channel<T> expects exactly 1 type argument; Vec<T> expects exactly 1 type argument; Vec element type cannot be '()'; Slice<T> expects exactly 1 type argument; Map<K, V> expects exactly 2 type arguments

- `E0301` — 'Some' expects 1 argument; cannot infer type for 'None'

- `E0302` — '; cannot infer Result<T, E> type for '

- `E0303` — unit variant '

- `E0304` — variant '

- `E0305` — cannot use '?' on '

- `E0306` — cannot use '?' on '

- `E0307` — '?' requires Option or Result operand, found '

- `E0310` — generic struct '

- `E0311` — generic function '

- `E0312` — type '

- `E0313` — duplicate trait '

- `E0314` — unknown trait '

- `E0315` — unknown target type '

- `E0316` — impl '

- `E0317` — method '

- `E0318` — type '

- `E0319` — could not infer generic type parameter '; cannot infer generic parameter '

- `E0320` — non-exhaustive match on 'bool': missing ; non-exhaustive match on '

- `E0322` — integer pattern does not match '; bool pattern does not match '; char pattern does not match '; string pattern does not match '

- `E0323` — 'None' pattern takes no payload; unit variant '

- `E0324` — expected 'Some(...)' or 'None' for '; expected 'Ok(...)' or 'Err(...)' for '; pattern enum '; variant pattern cannot match type '

- `E0325` — match guard must be bool, found '

- `E0326` — match arm type mismatch: expected '

- `E0330` — comptime evaluation exceeded step limit

- `E0331` — failed to evaluate 'comptime' block at compile time

## ownership and moves

- `E0401` — use of moved value '

- `E0402` — cannot move '; cannot move field '

- `E0403` — cannot move '

- `E0404` — cannot use '; cannot move '; partial move conflict on '

- `E0405` — cannot move out of borrowed parameter '

- `E0406` — alias '

- `E0410` — aliasing violation: overlapping exclusive 'inout' borrows of '

- `E0411` — aliasing violation: cannot borrow '

- `E0420` — region handle '

- `E0421` — cannot store region handle '

- `E0422` — 'region.alloc' expects exactly 1 argument

- `E0423` — region '

- `E0424` — region handle '

- `E0430` — spawning unsafe function '; call to unsafe function '

- `E0431` — function '

- `E0432` — function '

- `E0433` — function '

- `E0440` — cannot use Vec '

- `E0441` — cannot return '

- `E0442` — slice '

- `E0443` — cannot pass Vec '

- `E0444` — cannot store slice '; cannot send slice '

- `E0445` — cannot create a slice of a temporary or non-local Vec; bind the Vec to a variable first

## native backend and code generation

- `E0501` — data race prevented: spawned tasks have conflicting access to '

- `E0502` — task handle '

- `E0503` — cannot send non-Send task handle '; cannot send region handle '

- `E0505` — 'scope.spawn' expects exactly 1 function call argument; 'scope.spawn' requires a direct function call

- `E0506` — scope '; task handle '; channel '; AtomicI64 supports '.load()', '.store(val)', and '.add(delta)'; Args supports '.len()' and '.get(index)'; File supports '.is_open()', '.read_line()', '.read_all()', '.write(data)', '.seek(offset, whence)', '.tell()', '.flush()', and '.close()'; TcpStream supports '.is_open()', '.send(data)', '.recv(max)', and '.close()'; TcpListener supports '.is_open()', '.port()', '.accept()', and '.close()'; TlsStream supports '.is_open()', '.send(data)', '.recv(max)', and '.close()'; TlsListener supports '.is_open()', '.port()', '.accept()', and '.close()'; UdpSocket supports '.is_open()', '.port()', '.send(data)', '.send_to(host, port, data)', '.recv(max)', and '.close()'; str supports '.len()', '.is_empty()', '.slice(start, end)', '.find(needle)', '.rfind(needle)', '.contains(needle)', '.starts_with(prefix)', '.ends_with(suffix)', '.trim()', and '.parse_i64()'; String supports '.len()', '.is_empty()', '.push(data)', '.push_char(c)', '.clear()', and '.as_str()'; Vec supports '.len()', '.capacity()', '.is_empty()', '.push(val)', '.get(i)', '.pop()', '.set(i, val)', '.as_slice()', '.slice(start, end)', and '.clear()'; fixed array supports '.len()', '.as_slice()', '.slice(start, end)', and indexing; Slice supports '.len()', '.is_empty()', and '.get(index)'; Map supports '.len()', '.is_empty()', '.insert(key, val)', '.get(key)', '.contains(key)', '.remove(key)', '.clear()', and '.keys()'

- `E0507` — cannot infer element type for 'channel'; 'channel<T>(cap)' expects exactly 1 capacity argument; 'atomic_i64(init)' expects exactly 1 initial value

- `E0508` — cannot infer element type for 'vec'; 'vec<T>(cap)' expects exactly 1 capacity argument; Vec element type cannot be '()'; cannot infer key/value types for 'map'; 'map<K, V>(cap)' expects exactly 1 capacity argument

- `E0509` — 'await' is only allowed inside an 'async fn'

- `E0510` — 'await' expects a call to an 'async fn' or a value of type 'Task', found '

- `E0511` — call to async function '

## modules and imports

- `E0600` — could not open '

- `E0601` — cannot find module '; module '

- `E0602` — circular import: 

- `E0603` — module '

- `E0604` — '

- `E0605` — ambiguous function '

## warnings

- `W0321` — unreachable match arm after wildcard pattern

- `W0601` — unused variable '

- `W0602` — variable '

- `W0603` — function '; parameter '; type '; variable '

- `W0604` — empty 'unsafe' block

- `W0605` — unreachable statement
