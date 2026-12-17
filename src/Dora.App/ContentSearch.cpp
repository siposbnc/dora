#include "pch.h"

// The OLE DB GUIDs (DBGUID_DEFAULT...) are defined in this file rather than taken from a library.
#define DBINITCONSTANTS
#include <oledb.h>
#include <oledberr.h>
#include <msdasc.h>
#include <searchapi.h>

#include "ContentSearch.h"

#include "dora/core/windows_search.h"

#include <cstddef>
#include <vector>

using winrt::com_ptr;

namespace dora::app::content_search
{
    namespace
    {
        // CLSID_MSDAINITIALIZE (msdasc.h declares it; its definition lives in a library we do not link).
        constexpr GUID data_initialize_clsid{ 0x2206CDB0, 0x19C1, 0x11D1, { 0x89, 0xE0, 0x00, 0xC0, 0x4F, 0xD7, 0xA8, 0x29 } };
        constexpr std::size_t max_results = 5000;

        struct Com
        {
            HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ~Com()
            {
                if (SUCCEEDED(hr)) ::CoUninitialize();
            }
        };

        struct Text
        {
            PWSTR p = nullptr;
            ~Text() { ::CoTaskMemFree(p); }
        };

        // One row as the accessor writes it: the item's path as a VARIANT.
        struct Row
        {
            DBSTATUS status;
            DBLENGTH length;
            VARIANT value;
        };

        bool in_crawl_scope(ISearchCatalogManager* catalog, std::wstring const& root)
        {
            com_ptr<ISearchCrawlScopeManager> scopes;
            if (FAILED(catalog->GetCrawlScopeManager(scopes.put()))) return true; // can't tell: just ask the index
            std::wstring url = L"file:///" + root;
            if (url.back() != L'\\') url.push_back(L'\\');
            BOOL included = FALSE;
            if (FAILED(scopes->IncludedInCrawlScope(url.c_str(), &included))) return true;
            return included != FALSE;
        }
    }

    ::dora::core::EnumerateResult Run(std::wstring const& root, std::wstring const& query, bool include_hidden, bool include_system,
                                      std::stop_token stop, ::dora::core::EntryBatchCallback const& on_batch)
    {
        ::dora::core::EnumerateResult result;
        Com com;

        com_ptr<ISearchManager> manager;
        com_ptr<ISearchCatalogManager> catalog;
        if (FAILED(::CoCreateInstance(__uuidof(CSearchManager), nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(manager.put()))) ||
            FAILED(manager->GetCatalog(L"SystemIndex", catalog.put())))
        {
            result.error = error_no_service;
            return result;
        }
        if (!in_crawl_scope(catalog.get(), root))
        {
            result.error = error_not_indexed;
            return result;
        }

        // The SQL for the query, made by Windows Search itself from what was typed.
        com_ptr<ISearchQueryHelper> helper;
        if (FAILED(catalog->GetQueryHelper(helper.put())))
        {
            result.error = error_no_service;
            return result;
        }
        helper->put_QueryContentLocale(::GetUserDefaultLCID());
        helper->put_QueryKeywordLocale(::GetUserDefaultLCID());
        helper->put_QuerySyntax(SEARCH_ADVANCED_QUERY_SYNTAX);
        helper->put_QueryContentProperties(L"System.Search.Contents"); // the text inside files, not names
        helper->put_QuerySelectColumns(L"System.ItemPathDisplay");
        helper->put_QueryWhereRestrictions(::dora::core::windows_search_scope(root).c_str());
        helper->put_QueryMaxResults(static_cast<LONG>(max_results));
        Text sql, connection;
        if (FAILED(helper->GenerateSQLFromUserQuery(query.c_str(), &sql.p)) || FAILED(helper->get_ConnectionString(&connection.p)))
        {
            result.error = error_no_service;
            return result;
        }

        // OLE DB: data source -> session -> command -> rowset.
        com_ptr<IDataInitialize> init;
        com_ptr<IDBInitialize> source;
        com_ptr<IDBCreateSession> sessions;
        com_ptr<IDBCreateCommand> commands;
        com_ptr<ICommandText> command;
        com_ptr<IRowset> rowset;
        if (FAILED(::CoCreateInstance(data_initialize_clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(init.put()))) ||
            FAILED(init->GetDataSource(nullptr, CLSCTX_INPROC_SERVER, connection.p, __uuidof(IDBInitialize),
                                       reinterpret_cast<IUnknown**>(source.put()))) ||
            FAILED(source->Initialize()) || !(sessions = source.try_as<IDBCreateSession>()) ||
            FAILED(sessions->CreateSession(nullptr, __uuidof(IDBCreateCommand), reinterpret_cast<IUnknown**>(commands.put()))) ||
            FAILED(commands->CreateCommand(nullptr, __uuidof(ICommandText), reinterpret_cast<IUnknown**>(command.put()))) ||
            FAILED(command->SetCommandText(DBGUID_DEFAULT, sql.p)))
        {
            result.error = error_no_service;
            return result;
        }
        if (stop.stop_requested())
        {
            result.cancelled = true;
            return result;
        }
        if (FAILED(command->Execute(nullptr, __uuidof(IRowset), nullptr, nullptr, reinterpret_cast<IUnknown**>(rowset.put()))) || !rowset)
        {
            result.error = error_no_service;
            return result;
        }

        auto accessor = rowset.try_as<IAccessor>();
        if (!accessor)
        {
            result.error = error_no_service;
            return result;
        }
        DBBINDING binding{};
        binding.iOrdinal = 1;
        binding.obValue = offsetof(Row, value);
        binding.obLength = offsetof(Row, length);
        binding.obStatus = offsetof(Row, status);
        binding.dwPart = DBPART_VALUE | DBPART_LENGTH | DBPART_STATUS;
        binding.dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        binding.eParamIO = DBPARAMIO_NOTPARAM;
        binding.cbMaxLen = sizeof(VARIANT);
        binding.wType = DBTYPE_VARIANT;
        HACCESSOR handle = 0;
        DBBINDSTATUS bind_status{};
        if (FAILED(accessor->CreateAccessor(DBACCESSOR_ROWDATA, 1, &binding, sizeof(Row), &handle, &bind_status)))
        {
            result.error = error_no_service;
            return result;
        }

        std::vector<::dora::core::FileEntry> batch;
        for (;;)
        {
            if (stop.stop_requested())
            {
                result.cancelled = true;
                break;
            }
            HROW rows[64]{};
            HROW* rows_ptr = rows;
            DBCOUNTITEM obtained = 0;
            const HRESULT hr = rowset->GetNextRows(DB_NULL_HCHAPTER, 0, 64, &obtained, &rows_ptr);
            for (DBCOUNTITEM i = 0; i < obtained; ++i)
            {
                Row row{};
                ::VariantInit(&row.value);
                if (SUCCEEDED(rowset->GetData(rows[i], handle, &row)) && row.status == DBSTATUS_S_OK && row.value.vt == VT_BSTR &&
                    row.value.bstrVal)
                {
                    const std::wstring path{ row.value.bstrVal };
                    auto name = ::dora::core::relative_to(root, path);
                    WIN32_FILE_ATTRIBUTE_DATA data{};
                    // The index can be behind the disk: only what is still there, read from the disk.
                    if (name && ::GetFileAttributesExW(::dora::core::to_extended_length_path(path).c_str(), GetFileExInfoStandard, &data))
                    {
                        ::dora::core::FileEntry entry;
                        entry.name = std::move(*name);
                        entry.attributes = data.dwFileAttributes;
                        entry.size = entry.is_directory() ? 0 : (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                        entry.last_write = (static_cast<std::int64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
                        entry.creation = (static_cast<std::int64_t>(data.ftCreationTime.dwHighDateTime) << 32) | data.ftCreationTime.dwLowDateTime;
                        const bool hidden_ok = include_hidden || !entry.is_hidden();
                        const bool system_ok = include_system || !(entry.is_hidden() && entry.is_system());
                        if (hidden_ok && system_ok) batch.push_back(std::move(entry));
                    }
                }
                ::VariantClear(&row.value);
            }
            if (obtained) rowset->ReleaseRows(obtained, rows, nullptr, nullptr, nullptr);
            if (!batch.empty())
            {
                result.count += batch.size();
                on_batch(std::span<const ::dora::core::FileEntry>{ batch });
                batch.clear();
            }
            if (hr != S_OK || obtained == 0 || result.count >= max_results) break; // DB_S_ENDOFROWSET or an error
        }
        accessor->ReleaseAccessor(handle, nullptr);
        return result;
    }
}
