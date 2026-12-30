#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

// Where a game keeps Unreal's names and objects, and how these are laid out. Unreal exports no functions to ask,
// so the tables are recognised by their contents, and offsets by facts that hold in every game: Vector has the
// members X, Y and Z next to each other, Actor.RootComponent refers to SceneComponent, and so on. What changed over
// time is told apart the same way and not by the version, which some games leave out.
namespace lens::unreal {

// False if the memory cannot be read, or written. Objects may disappear or be half built, so nothing is read directly.
bool copy(const void* from, void* to, std::size_t bytes);

template <class T> T get(const void* base, std::size_t offset = 0) {
    T v{};
    return base && copy(static_cast<const std::uint8_t*>(base) + offset, &v, sizeof(T)) ? v : T{};
}

struct Name {
    std::int32_t index{}, number{};
    bool operator==(const Name&) const = default;
};

struct Layout {
    static constexpr std::size_t kPointer = sizeof(void*);
    // UObject; these have never changed
    static constexpr std::size_t flags = kPointer, index = kPointer + 4, cls = kPointer + 8, name = 2 * kPointer + 8, outer = 2 * kPointer + 16,
                                 object_size = 3 * kPointer + 16;
    std::size_t next{};                                           // UField
    std::size_t super{}, children{}, struct_size{};               // UStruct
    // Properties: objects like all others until 4.24, since 4.25 FFields, which are in no table and have classes of their own.
    bool fields{};
    std::size_t properties{};                                       // UStruct: the first one; the same as `children` if they are objects
    std::size_t field_class{}, field_next{}, field_name{};
    std::size_t dim{}, element_size{}, property_flags{}, offset{};
    std::size_t data{};                                           // what each kind of property adds, for example its class
    std::size_t inner{};                                          // of an array
    bool large{};                                                 // vectors consist of doubles: 5.0 and later
    std::size_t enum_names{}, enum_stride{};                      // UEnum
    std::size_t function_flags{}, code{};                         // UFunction
    void* interpreter{};                                          // runs the byte code of every Blueprint function; null if not found
    // What Blueprints do wrong goes through these, even where the engine then drops it; null if not found.
    void* exception{};                                            // (const UObject*, FFrame&, const FScriptExceptionInfo&)
    const void* exception_list{};                                 // x86: `exception` is a member function of this and maybe of others
    void* message{};                                              // (const wchar_t*, ELogVerbosity, FName)
    std::size_t process_event{};                                  // UObject: its place among the virtual functions; 0 if not found
};

class Tables {
public:
    // Returns an empty string on success. Takes a moment; any thread.
    std::string find();

    std::string text(Name name) const;
    std::size_t object_count() const;
    const void* object(std::size_t index) const;
    const void* object_with_serial(std::size_t index, std::int32_t serial) const;  // null if it is another one by now
    std::int32_t serial(std::size_t index) const;  // 0 until something has a weak pointer to the object
    std::uint32_t item_flags(std::size_t index) const;
    const Layout& layout() const { return layout_; }

    // The classes that describe everything else.
    const void *object_class{}, *class_class{}, *struct_class{}, *enum_class{}, *function_class{}, *property_class{}, *actor_class{}, *component_class{};

private:
    bool find_names(const class Regions& regions);
    bool find_name_pool(const class Regions& regions);
    bool find_objects(const class Regions& regions);
    const char* find_layout(const class Regions& regions);  // returns what is missing
    void find_process_event(const void* object);
    void find_interpreter();
    void find_reporters();
    const std::string& entry(std::int32_t index) const;

    const std::uint8_t* item(std::size_t index) const;

    const void* names_{};
    bool pool_{};  // since 4.23
    std::int32_t name_count_{};
    std::size_t entry_text_{};
    const void* objects_{};  // pointer, maximum, count; since 4.20 there is another pointer after the first
    bool chunked_{};
    std::size_t item_size_{};
    Layout layout_;
    mutable std::unordered_map<std::int32_t, std::string> known_;
};

// What FCoreDelegates::MountPak is bound to: FPakPlatformFile::HandleMountPakDelegate(const FString& file, int32 order, ...)
// and the FPakPlatformFile. Null if the game reads no paks or it is not found, as on x86. Takes a moment.
struct PakMount {
    void *function{}, *object{};
};
PakMount find_pak_mount();

bool is_unreal();
// For example "4.14"; empty if the game does not tell.
std::string engine_version();

}  // namespace lens::unreal
