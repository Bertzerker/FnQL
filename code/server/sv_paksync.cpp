/*
===========================================================================
Copyright (C) 2026 FnQL contributors

FnQL is free software; you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation; either version 2 of the License, or (at your option) any later
version.
===========================================================================
*/

#include "server.h"
#include "../qcommon/dl_sources.hpp"

#include <array>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef USE_CURL
#ifdef USE_LOCAL_HEADERS
#include "curl/curl.h"
#else
#include <curl/curl.h>
#endif

#ifdef _WIN32
#define SV_DEFAULT_CURL_LIB "libcurl-3.dll"
#elif defined(__APPLE__)
#define SV_DEFAULT_CURL_LIB "libcurl.dylib"
#else
#define SV_DEFAULT_CURL_LIB "libcurl.so.4"
#define SV_ALTERNATE_CURL_LIB "libcurl.so.3"
#endif

namespace {

constexpr std::size_t kMaxServerManifestBytes = 4u * 1024u * 1024u;

struct ServerCurlApi {
	void *lib = nullptr;
	CURL *(*easy_init)( void ) = nullptr;
	CURLcode (*easy_setopt)( CURL *curl, CURLoption option, ... ) = nullptr;
	void (*easy_cleanup)( CURL *curl ) = nullptr;
	CURLcode (*easy_getinfo)( CURL *curl, CURLINFO info, ... ) = nullptr;
	const char *(*easy_strerror)( CURLcode ) = nullptr;
	CURLM *(*multi_init)( void ) = nullptr;
	CURLMcode (*multi_add_handle)( CURLM *multi, CURL *easy ) = nullptr;
	CURLMcode (*multi_remove_handle)( CURLM *multi, CURL *easy ) = nullptr;
	CURLMcode (*multi_perform)( CURLM *multi, int *running ) = nullptr;
	CURLMcode (*multi_cleanup)( CURLM *multi ) = nullptr;
	CURLMsg *(*multi_info_read)( CURLM *multi, int *msgs ) = nullptr;

	bool EnsureLoaded() {
		if ( easy_init && multi_init ) {
			return true;
		}
#ifdef USE_CURL_DLOPEN
		if ( !lib ) {
			lib = Sys_LoadLibrary( SV_DEFAULT_CURL_LIB );
#ifdef SV_ALTERNATE_CURL_LIB
			if ( !lib ) {
				lib = Sys_LoadLibrary( SV_ALTERNATE_CURL_LIB );
			}
#endif
			if ( !lib ) {
				return false;
			}
		}
		Sys_LoadFunctionErrors();
		auto loadFn = [&]( auto &fn, const char *name ) {
			fn = reinterpret_cast<std::remove_reference_t<decltype( fn )>>( Sys_LoadFunction( lib, name ) );
		};
		loadFn( easy_init, "curl_easy_init" );
		loadFn( easy_setopt, "curl_easy_setopt" );
		loadFn( easy_cleanup, "curl_easy_cleanup" );
		loadFn( easy_getinfo, "curl_easy_getinfo" );
		loadFn( easy_strerror, "curl_easy_strerror" );
		loadFn( multi_init, "curl_multi_init" );
		loadFn( multi_add_handle, "curl_multi_add_handle" );
		loadFn( multi_remove_handle, "curl_multi_remove_handle" );
		loadFn( multi_perform, "curl_multi_perform" );
		loadFn( multi_cleanup, "curl_multi_cleanup" );
		loadFn( multi_info_read, "curl_multi_info_read" );
		if ( Sys_LoadFunctionErrors() ) {
			Unload();
			return false;
		}
		return true;
#else
		easy_init = curl_easy_init;
		easy_setopt = curl_easy_setopt;
		easy_cleanup = curl_easy_cleanup;
		easy_getinfo = curl_easy_getinfo;
		easy_strerror = curl_easy_strerror;
		multi_init = curl_multi_init;
		multi_add_handle = curl_multi_add_handle;
		multi_remove_handle = curl_multi_remove_handle;
		multi_perform = curl_multi_perform;
		multi_cleanup = curl_multi_cleanup;
		multi_info_read = curl_multi_info_read;
		return true;
#endif
	}

	void Unload() {
#ifdef USE_CURL_DLOPEN
		if ( lib ) {
			Sys_UnloadLibrary( lib );
			lib = nullptr;
		}
#endif
		easy_init = nullptr;
		easy_setopt = nullptr;
		easy_cleanup = nullptr;
		easy_getinfo = nullptr;
		easy_strerror = nullptr;
		multi_init = nullptr;
		multi_add_handle = nullptr;
		multi_remove_handle = nullptr;
		multi_perform = nullptr;
		multi_cleanup = nullptr;
		multi_info_read = nullptr;
	}
};

struct ServerPakSyncState {
	enum class Phase : std::uint8_t {
		Idle,
		ResolveFolders,
		ResolveManifest
	};

	bool active = false;
	bool verbose = false;
	Phase phase = Phase::Idle;
	ServerCurlApi curl;
	CURLM *multi = nullptr;
	CURL *easy = nullptr;
	std::string currentUrl;
	std::string memoryBuffer;

	std::vector<std::string> mirrors;
	std::string explicitManifestUrl;
	std::unordered_map<std::string, std::vector<fnql::dl::DriveEntry>> folderCache;
	std::vector<std::string> pendingFolderIds;
	std::vector<std::string> currentFolderListingUrls;
	std::size_t currentFolderListingIdx = 0;
	std::vector<std::string> manifestUrls;
	std::size_t manifestIdx = 0;

	void CleanupTransfer() {
		if ( multi && easy && curl.multi_remove_handle ) {
			curl.multi_remove_handle( multi, easy );
		}
		if ( easy && curl.easy_cleanup ) {
			curl.easy_cleanup( easy );
			easy = nullptr;
		}
		memoryBuffer.clear();
	}

	void Reset() {
		CleanupTransfer();
		if ( multi && curl.multi_cleanup ) {
			curl.multi_cleanup( multi );
			multi = nullptr;
		}
		active = false;
		verbose = false;
		phase = Phase::Idle;
		currentUrl.clear();
		mirrors.clear();
		explicitManifestUrl.clear();
		folderCache.clear();
		pendingFolderIds.clear();
		currentFolderListingUrls.clear();
		currentFolderListingIdx = 0;
		manifestUrls.clear();
		manifestIdx = 0;
	}
};

ServerPakSyncState svPakSync;

size_t ServerPakSyncWriteCallback( void *buffer, size_t size, size_t nmemb, void *userdata ) {
	const size_t bytes = size * nmemb;
	auto *out = static_cast<std::string *>( userdata );
	if ( !out || out->size() + bytes > kMaxServerManifestBytes ) {
		return 0;
	}
	out->append( static_cast<const char *>( buffer ), bytes );
	return bytes;
}

bool ServerPakSyncAttach( const char *url ) {
	svPakSync.CleanupTransfer();
	if ( !svPakSync.curl.EnsureLoaded() ) {
		return false;
	}
	if ( !svPakSync.multi ) {
		svPakSync.multi = svPakSync.curl.multi_init();
		if ( !svPakSync.multi ) {
			return false;
		}
	}
	svPakSync.easy = svPakSync.curl.easy_init();
	if ( !svPakSync.easy ) {
		return false;
	}
	svPakSync.currentUrl = url ? url : "";
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_URL, svPakSync.currentUrl.c_str() );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_USERAGENT, Q3_VERSION );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_WRITEFUNCTION, ServerPakSyncWriteCallback );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_WRITEDATA, &svPakSync.memoryBuffer );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_NOPROGRESS, 1L );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_FAILONERROR, 1L );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_FOLLOWLOCATION, 1L );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_MAXREDIRS, 10L );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_CONNECTTIMEOUT, 10L );
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_TIMEOUT, 20L );
#if CURL_AT_LEAST_VERSION(7, 85, 0)
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_PROTOCOLS_STR, "http,https,ftp,ftps" );
#else
	svPakSync.curl.easy_setopt( svPakSync.easy, CURLOPT_PROTOCOLS,
		CURLPROTO_HTTP | CURLPROTO_HTTPS | CURLPROTO_FTP | CURLPROTO_FTPS );
#endif
	if ( svPakSync.curl.multi_add_handle( svPakSync.multi, svPakSync.easy ) != CURLM_OK ) {
		svPakSync.curl.easy_cleanup( svPakSync.easy );
		svPakSync.easy = nullptr;
		return false;
	}
	return true;
}

std::vector<fnql::dl::PakVersionSnapshot> CollectLocalServerPaks() {
	std::vector<fnql::dl::PakVersionSnapshot> paks;
	constexpr int kMaxPaks = 256;
	std::array<char, BIG_INFO_STRING> namesBuf{};
	std::array<int, kMaxPaks> checksums{};
	std::array<unsigned int, kMaxPaks> buildTimes{};
	const int count = FS_GetLoadedNonBasePaks(
		namesBuf.data(), static_cast<int>( namesBuf.size() ),
		checksums.data(), buildTimes.data(), kMaxPaks );
	std::istringstream iss( namesBuf.data() );
	std::string name;
	int idx = 0;
	while ( iss >> name && idx < count ) {
		fnql::dl::PakVersionSnapshot s;
		s.name = fnql::dl::NormalizePakName( name );
		s.checksum = checksums[idx];
		s.dosDate = buildTimes[idx];
		s.present = true;
		paks.push_back( std::move( s ) );
		++idx;
	}
	return paks;
}

void ReportServerAgainstManifest( const fnql::dl::PakManifest *manifest ) {
	const std::vector<fnql::dl::PakVersionSnapshot> serverPaks = CollectLocalServerPaks();
	if ( !manifest ) {
		Cvar_Set( "sv_pakSyncStatus", "no_manifest" );
		if ( svPakSync.verbose ) {
			Com_Printf( "[PakSync] No remote fnql-manifest.json found on configured mirrors (%u local paks loaded):\n",
				static_cast<unsigned int>( serverPaks.size() ) );
			for ( const fnql::dl::PakVersionSnapshot &s : serverPaks ) {
				Com_Printf( "  %-40s crc=%s built=%s\n",
					s.name.c_str(),
					fnql::dl::FormatChecksumHex( s.checksum ).c_str(),
					fnql::dl::FormatDosDate( s.dosDate ).c_str() );
			}
		}
		return;
	}

	int outdatedCount = 0;
	int missingOnMirrorCount = 0;
	for ( const fnql::dl::PakVersionSnapshot &s : serverPaks ) {
		const fnql::dl::ManifestPakEntry *m = fnql::dl::FindManifestPak( *manifest, s.name );
		if ( !m ) {
			++missingOnMirrorCount;
			if ( svPakSync.verbose ) {
				Com_Printf( S_COLOR_YELLOW "[PakSync] NOT_IN_MANIFEST %-38s server=%s (%s)\n",
					s.name.c_str(),
					fnql::dl::FormatChecksumHex( s.checksum ).c_str(),
					fnql::dl::FormatDosDate( s.dosDate ).c_str() );
			}
			continue;
		}
		if ( m->hasChecksum && m->checksum != s.checksum ) {
			++outdatedCount;
			Com_Printf( S_COLOR_RED
				"[PakSync] SERVER_OUTDATED %-38s server=%s (%s) mirror=%s (%s)\n",
				s.name.c_str(),
				fnql::dl::FormatChecksumHex( s.checksum ).c_str(),
				fnql::dl::FormatDosDate( s.dosDate ).c_str(),
				fnql::dl::FormatChecksumHex( m->checksum ).c_str(),
				fnql::dl::FormatDosDate( m->dosDate ).c_str() );
		} else if ( svPakSync.verbose ) {
			Com_Printf( S_COLOR_GREEN "[PakSync] UP_TO_DATE      %-38s crc=%s (%s)\n",
				s.name.c_str(),
				fnql::dl::FormatChecksumHex( s.checksum ).c_str(),
				fnql::dl::FormatDosDate( s.dosDate ).c_str() );
		}
	}

	if ( outdatedCount > 0 ) {
		Cvar_Set( "sv_pakSyncStatus", va( "server_outdated:%d", outdatedCount ) );
		Com_Printf( S_COLOR_RED
			"[PakSync] WARNING: %d server pak(s) do not match mirror manifest!\n",
			outdatedCount );
	} else {
		Cvar_Set( "sv_pakSyncStatus", "ok" );
		if ( svPakSync.verbose ) {
			Com_Printf( S_COLOR_GREEN "[PakSync] Server paks match mirror manifest (%d checked, %d not in manifest).\n",
				static_cast<int>( serverPaks.size() ), missingOnMirrorCount );
		}
	}
}

bool ServerPakSyncAdvance() {
	while ( true ) {
		if ( svPakSync.phase == ServerPakSyncState::Phase::ResolveFolders ) {
			if ( !svPakSync.currentFolderListingUrls.empty() &&
				svPakSync.currentFolderListingIdx < svPakSync.currentFolderListingUrls.size() ) {
				const std::string &url = svPakSync.currentFolderListingUrls[svPakSync.currentFolderListingIdx++];
				if ( ServerPakSyncAttach( url.c_str() ) ) {
					return true;
				}
				continue;
			}
			if ( !svPakSync.pendingFolderIds.empty() ) {
				const std::string id = svPakSync.pendingFolderIds.front();
				svPakSync.pendingFolderIds.erase( svPakSync.pendingFolderIds.begin() );
				svPakSync.currentFolderListingUrls = fnql::dl::BuildGoogleDriveFolderListingUrls( id );
				svPakSync.currentFolderListingIdx = 0;
				continue;
			}
			svPakSync.manifestUrls = fnql::dl::BuildManifestCandidateUrls(
				svPakSync.explicitManifestUrl, svPakSync.mirrors, svPakSync.folderCache );
			svPakSync.manifestIdx = 0;
			svPakSync.phase = ServerPakSyncState::Phase::ResolveManifest;
			continue;
		}

		if ( svPakSync.phase == ServerPakSyncState::Phase::ResolveManifest ) {
			if ( svPakSync.manifestIdx < svPakSync.manifestUrls.size() ) {
				const std::string &url = svPakSync.manifestUrls[svPakSync.manifestIdx++];
				if ( ServerPakSyncAttach( url.c_str() ) ) {
					return true;
				}
				continue;
			}
			ReportServerAgainstManifest( nullptr );
			return false;
		}

		return false;
	}
}

} // namespace
#endif // USE_CURL

void SV_PakSync_StartCheck( qboolean verbose ) {
	std::string combined;
	const char *mirrors = Cvar_VariableString( "sv_dlMirrors" );
	const char *dlUrl = Cvar_VariableString( "sv_dlURL" );
	const char *manifestUrl = Cvar_VariableString( "sv_dlManifest" );
	if ( mirrors && *mirrors ) {
		combined += mirrors;
	}
	if ( dlUrl && *dlUrl ) {
		if ( !combined.empty() ) {
			combined.push_back( ' ' );
		}
		combined += dlUrl;
	}

	const std::vector<std::string> mirrorList = fnql::dl::ParseMirrorList( combined );
	if ( mirrorList.empty() && ( !manifestUrl || !*manifestUrl ) ) {
		if ( verbose ) {
			Com_Printf( "[PakSync] No sv_dlMirrors, sv_dlURL, or sv_dlManifest configured.\n" );
		}
		return;
	}

#ifdef USE_CURL
	svPakSync.Reset();
	if ( !svPakSync.curl.EnsureLoaded() ) {
		if ( verbose ) {
			Com_Printf( S_COLOR_YELLOW "[PakSync] libcurl unavailable on server; skipping remote manifest probe.\n" );
		}
		return;
	}
	svPakSync.active = true;
	svPakSync.verbose = verbose != qfalse;
	svPakSync.mirrors = mirrorList;
	svPakSync.explicitManifestUrl = manifestUrl ? manifestUrl : "";
	for ( const std::string &m : svPakSync.mirrors ) {
		const fnql::dl::MirrorSource src = fnql::dl::ClassifyMirrorSource( m );
		if ( src.kind == fnql::dl::SourceKind::GoogleDriveFolder ) {
			svPakSync.pendingFolderIds.push_back( src.driveId );
		} else if ( src.kind == fnql::dl::SourceKind::ManifestJson && svPakSync.explicitManifestUrl.empty() ) {
			svPakSync.explicitManifestUrl = m;
		}
	}
	svPakSync.phase = ServerPakSyncState::Phase::ResolveFolders;
	if ( !ServerPakSyncAdvance() ) {
		svPakSync.Reset();
	}
#else
	if ( verbose ) {
		constexpr int kMaxPaks = 256;
		std::array<char, BIG_INFO_STRING> namesBuf{};
		std::array<int, kMaxPaks> checksums{};
		std::array<unsigned int, kMaxPaks> buildTimes{};
		const int count = FS_GetLoadedNonBasePaks(
			namesBuf.data(), static_cast<int>( namesBuf.size() ),
			checksums.data(), buildTimes.data(), kMaxPaks );
		Com_Printf( "[PakSync] Server compiled without cURL; %d local pak(s) loaded (status=%s):\n",
			count, Cvar_VariableString( "sv_pakSyncStatus" ) );
		std::istringstream iss( namesBuf.data() );
		std::string name;
		int idx = 0;
		while ( iss >> name && idx < count ) {
			Com_Printf( "  %-40s crc=%s built=%s\n",
				name.c_str(),
				fnql::dl::FormatChecksumHex( checksums[idx] ).c_str(),
				fnql::dl::FormatDosDate( buildTimes[idx] ).c_str() );
			++idx;
		}
	}
#endif
}

void SV_PakSync_Frame( void ) {
#ifdef USE_CURL
	if ( !svPakSync.active || !svPakSync.multi ) {
		return;
	}

	int running = 0;
	CURLMcode res = svPakSync.curl.multi_perform( svPakSync.multi, &running );
	int steps = 0;
	while ( res == CURLM_CALL_MULTI_PERFORM && steps < 32 ) {
		res = svPakSync.curl.multi_perform( svPakSync.multi, &running );
		++steps;
	}
	if ( res == CURLM_CALL_MULTI_PERFORM ) {
		return;
	}

	int msgs = 0;
	CURLMsg *msg = svPakSync.curl.multi_info_read( svPakSync.multi, &msgs );
	if ( !msg ) {
		return;
	}

	const CURLcode result = msg->data.result;
	if ( svPakSync.phase == ServerPakSyncState::Phase::ResolveFolders ) {
		if ( result == CURLE_OK && !svPakSync.memoryBuffer.empty() ) {
			std::vector<fnql::dl::DriveEntry> entries =
				fnql::dl::ParseGoogleDriveFolderHtml( svPakSync.memoryBuffer );
			if ( !entries.empty() ) {
				const fnql::dl::MirrorSource src = fnql::dl::ClassifyMirrorSource( svPakSync.currentUrl );
				if ( !src.driveId.empty() ) {
					svPakSync.folderCache[src.driveId] = std::move( entries );
				}
				svPakSync.currentFolderListingUrls.clear();
				svPakSync.currentFolderListingIdx = 0;
			}
		}
	} else if ( svPakSync.phase == ServerPakSyncState::Phase::ResolveManifest ) {
		if ( result == CURLE_OK && !svPakSync.memoryBuffer.empty() ) {
			fnql::dl::PakManifest parsed;
			if ( fnql::dl::ParsePakManifestJson( svPakSync.memoryBuffer, parsed ) ) {
				ReportServerAgainstManifest( &parsed );
				svPakSync.Reset();
				return;
			}
		}
	}

	if ( !ServerPakSyncAdvance() ) {
		svPakSync.Reset();
	}
#endif
}

void SV_PakSync_Shutdown( void ) {
#ifdef USE_CURL
	svPakSync.Reset();
	svPakSync.curl.Unload();
#endif
}

void SV_CheckPaks_f( void ) {
	if ( !com_sv_running || !com_sv_running->integer ) {
		Com_Printf( "Server is not running.\n" );
		return;
	}
	SV_PakSync_StartCheck( qtrue );
}
