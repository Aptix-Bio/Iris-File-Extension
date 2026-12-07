/**
 * @file IFE_Failure.hpp
 * @brief How a failure leaves IFE: thrown inside the module, returned as an
 *        `Iris::Result` at its boundary. Throwing inside lets RAII unwind a
 *        failure from any depth without leaking; returning a `Result` at the
 *        boundary keeps an exception from unwinding into a consumer's code.
 * @copyright Iris Developers, 2025-2026
 *
 * A read deep in the block graph throws a `Failure` at the point it fails,
 * carrying IFE's `FileError`, the offending value and the location of the
 * throw; RAII unwinds whatever it held. Every public function wraps its body
 * in `boundary()`, which catches by type and returns the `Result`, so no
 * exception crosses the API and a consumer reads the code with
 * `result.code_as<FileError>()`.
 *
 * Private to src/: never installed, never included by a public header.
 */
#ifndef IFE_Failure_hpp
#define IFE_Failure_hpp

#include <concepts>
#include <exception>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "IrisFileExtension.hpp"   // FileError, Iris::Result

namespace Iris::File {

/// Every failure this library reports: its own domain and code, the message,
/// and where it was made.
inline Result failure(FileError code, std::string message,
                      Location where = Location::here()) noexcept {
    return Result::failure(Domain::IRIS_FILE_EXTENSION, code, std::move(message), where);
}

namespace blocks { struct Status; }

/// A generated check's Status as a Result: success for OK, otherwise its
/// FileError and a message naming the block, the field, the byte it sits at
/// and the values found and expected. The one place a Status becomes text
/// (IFE_Runtime.cpp).
Result to_result(const blocks::Status& status) noexcept;

// RTM Cipher_02, Write_05
/// A generated block handle as a refusal reads it: its type's name, where it
/// lies, whether it validates, and the check that failed when it does not.
/// The Parser refuses such a block in a file it reads; the Builder refuses
/// one a caller names at finalize.
template <class Block>
concept BlockHandle = requires(const Block& block) {
    { Block::type } -> std::convertible_to<const char*>;
    { block.__offset } -> std::convertible_to<Offset>;
    static_cast<bool>(block);
    { block.validate() } -> std::convertible_to<blocks::Status>;
};

/// A failure thrown inside the module. Derived from std::runtime_error so its
/// message is copied without allocating, as an exception's must be.
class Failure : public std::runtime_error {
public:
    Failure(FileError code, const std::string& message,
            Location where = Location::here())
        : std::runtime_error(message), _code(code), _where(where) {}
    /// A Result another boundary returned, rethrown with its code and place.
    explicit Failure(const Result& result)
        : Failure(result.code_as<FileError>(), result.message, result.where) {}

    [[nodiscard]] Result result() const noexcept { return failure(_code, what(), _where); }

private:
    FileError            _code;
    Location             _where;
};

/**
 * @brief Run @p body as the boundary of the public function @p name.
 *
 * Success when the body returns; otherwise the failure it threw, caught by
 * type: a `Failure` keeps its code and place; `std::bad_alloc` is
 * OUT_OF_MEMORY; `std::system_error` (a thread the system would not start) is
 * SYSTEM_ERROR naming the system's message; any other exception is
 * UNEXPECTED_EXCEPTION naming its message and the function. The body writes its outputs only once it can no
 * longer fail, so a failed call leaves them as the caller had them.
 */
template <std::invocable Body>
Result boundary(std::string_view name, Body&& body,
                Location where = Location::here()) noexcept {
    try {
        std::forward<Body>(body)();
        return Result::success(where);
    } catch (const Failure& thrown) {
        return thrown.result();
    } catch (const std::bad_alloc&) {
        return failure(FileError::OUT_OF_MEMORY, std::string(name) + " ran out of memory", where);
    } catch (const std::system_error& refused) {
        return failure(FileError::SYSTEM_ERROR, std::string(name) + ": the operating system refused it (" +
                       refused.code().message() + ")", where);
    } catch (const std::exception& error) {
        return failure(FileError::UNEXPECTED_EXCEPTION,
                       std::string(name) + " caught an unexpected exception: " + error.what(), where);
    } catch (...) {
        // The last handler at a boundary (style guide, Errors): nothing in IFE
        // throws a type outside std::exception, so this names one that did.
        return failure(FileError::UNEXPECTED_EXCEPTION,
                       std::string(name) + " caught an exception of a type outside std::exception", where);
    }
}

}  // namespace Iris::File

#endif  // IFE_Failure_hpp
