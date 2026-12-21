// Paged file input and its Context/SourceMap integration. Include this header
// for FileSource and from_file(); peglib/core.h handles in-memory input.
#pragma once
#include "peglib/context.h"
#include "peglib/diagnostic_format.h"
#include "peglib/file_source.h"
#include "peglib/sourcemap.h"

#include <concepts>
#include <cstddef>
#include <string>
#include <utility>

namespace peg
{

template<class CharT, class UserData, class Diag>
template<class C, std::size_t PageSize>
    requires std::same_as<C, CharT>
Context<CharT, UserData, Diag>::Context(FileSource<C, PageSize>&& fs)
    : m_input{std::make_unique<FileSourceSource<C, PageSize>>(std::move(fs))},
      m_fast_data{nullptr}, m_input_size{m_input->size()}
{}

template<class CharT, class UserData, class Diag>
template<class C, std::size_t PageSize, class U>
    requires(std::same_as<C, CharT> && std::same_as<U, UserData>)
Context<CharT, UserData, Diag>::Context(FileSource<C, PageSize>&& fs, U user)
    : Context(std::move(fs))
{
    m_user = std::move(user);
}

template<std::size_t PageSize>
SourceMap::SourceMap(const FileSource<char, PageSize>& source)
    : m_file_source{&source}, m_file_size{&SourceMap::impl_size<FileSource<char, PageSize>>},
      m_file_at{&SourceMap::impl_at<FileSource<char, PageSize>>}
{
    prescan_file();
}

// Context over a file, opened by FileSource (page size in elements). With
// user data, it is taken by value, as the constructors take it: an lvalue is
// copied, and whatever is passed names the type of the data, not of the
// member (from_file(path, data) is the Context that Context{input, data} is).
template<class CharT, std::size_t PageSize = 4096>
auto from_file(const std::string& path)
{
    return Context<CharT>(FileSource<CharT, PageSize>(path));
}

template<class CharT, std::size_t PageSize = 4096, class U>
auto from_file(const std::string& path, U user)
{
    return Context<CharT, U>(FileSource<CharT, PageSize>(path), std::move(user));
}

} // namespace peg
