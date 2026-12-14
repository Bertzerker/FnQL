/*
===========================================================================
Copyright (C) 2026 FnQL contributors

FnQL is free software; you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation; either version 2 of the License, or (at your option) any later
version.
===========================================================================
*/

#ifndef FNQL_DL_SOURCES_HPP
#define FNQL_DL_SOURCES_HPP

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fnql::dl {

inline constexpr std::size_t kMaxDownloadUrlLength = 2048;

enum class SourceKind : std::uint8_t {
	Invalid,
	DirectHttps,
	GoogleDriveFolder,
	GoogleDriveFile,
	GitHubRepo,
	GitHubReleases,
	GitHubRaw,
	ManifestJson
};

struct MirrorSource {
	SourceKind kind = SourceKind::Invalid;
	std::string rawUrl;
	std::string normalizedUrl;
	std::string owner;
	std::string repo;
	std::string branch;
	std::string subPath;
	std::string driveId;
};

struct DriveEntry {
	std::string id;
	std::string name;
	bool isFolder = false;
};

struct ManifestPakEntry {
	std::string name;      // e.g. "afterlive/afterlive-ui.pk3"
	std::string baseName;  // e.g. "afterlive-ui.pk3"
	std::int32_t checksum = 0;
	bool hasChecksum = false;
	std::uint64_t size = 0;
	std::uint32_t dosDate = 0;
	std::string version;
	std::string sha256;
	std::string gdriveId;
	std::vector<std::string> urls;
};

struct PakManifest {
	int schema = 1;
	std::string generatedAt;
	std::vector<std::string> mirrors;
	std::vector<ManifestPakEntry> paks;
};

struct PakVersionSnapshot {
	std::string name;         // e.g. "afterlive/afterlive-ui.pk3"
	std::int32_t checksum = 0;
	std::uint32_t dosDate = 0; // Packed MS-DOS date/time from ZIP central dir
	bool present = false;
};

enum class PakSyncVerdict : std::uint8_t {
	UpToDate,
	ClientMissing,
	ClientOutdated,
	ServerOutdated,
	ClientAhead,
	ChecksumMismatch,
	MirrorMissing
};

struct PakSyncFinding {
	std::string name;
	PakSyncVerdict verdict = PakSyncVerdict::UpToDate;
	std::int32_t clientChecksum = 0;
	std::int32_t serverChecksum = 0;
	std::int32_t manifestChecksum = 0;
	std::uint32_t clientDosDate = 0;
	std::uint32_t serverDosDate = 0;
	std::uint32_t manifestDosDate = 0;
	bool hasClient = false;
	bool hasServer = false;
	bool hasManifest = false;
};

// Validates that url uses http://, https://, ftp://, or ftps:// and has no
// control characters or excessive length.
bool IsAllowedRemoteUrl( std::string_view url );

// Splits a mirror list on whitespace, ',', ';', or '|', preserving order and
// deduplicating entries. Only allowed remote URLs are kept.
std::vector<std::string> ParseMirrorList( std::string_view text );

// Classifies a mirror or download URL into DirectHttps, Google Drive, GitHub,
// or ManifestJson and extracts structured metadata (IDs, owner/repo/branch).
MirrorSource ClassifyMirrorSource( std::string_view url );

// Returns the direct download URL for a Google Drive file ID.
std::string BuildGoogleDriveFileUrl( std::string_view fileId );

// Returns the embedded folder listing URL and fallback folder page URL for a
// Google Drive folder ID.
std::vector<std::string> BuildGoogleDriveFolderListingUrls( std::string_view folderId );

// Extracts file/subfolder entries from Google Drive's embeddedfolderview HTML
// or standard folder page HTML.
std::vector<DriveEntry> ParseGoogleDriveFolderHtml( std::string_view html );

// Checks if downloaded payload looks like a Google Drive virus-scan HTML page
// and extracts the confirmed download URL if present.
std::string ExtractGoogleDriveConfirmUrl( std::string_view html, std::string_view fallbackUrl );

// Returns true if payload starts with a Git LFS pointer signature.
bool IsGitLfsPointer( std::string_view payload );

// Parses fnql-manifest.json text into PakManifest. Returns false on malformed JSON.
bool ParsePakManifestJson( std::string_view jsonText, PakManifest &out );

// Finds a manifest entry matching remoteName (exact normalized path first, then basename).
const ManifestPakEntry *FindManifestPak( const PakManifest &manifest, std::string_view remoteName );

// Builds ordered, deduplicated candidate download URLs for a requested pak
// (e.g. "afterlive/afterlive-ui.pk3") across all mirrors, Google Drive folder
// caches, and optional manifest metadata.
std::vector<std::string> BuildCandidateUrlsForFile(
	std::string_view remoteName,
	const std::vector<std::string> &mirrors,
	const std::unordered_map<std::string, std::vector<DriveEntry>> &driveFolderCache,
	const PakManifest *manifest,
	const std::int32_t *expectedChecksum = nullptr );

// Builds candidate URLs to probe for fnql-manifest.json across mirror roots.
std::vector<std::string> BuildManifestCandidateUrls(
	std::string_view explicitManifestUrl,
	const std::vector<std::string> &mirrors,
	const std::unordered_map<std::string, std::vector<DriveEntry>> &driveFolderCache );

// Normalizes a pak name to include ".pk3" if no ".pk3"/".pak" extension is present.
std::string NormalizePakName( std::string_view name );

// Strips game directory prefix, returning only the basename (e.g. "afterlive-ui.pk3").
std::string PakBaseName( std::string_view name );

// Evaluates client, server, and optional manifest pak snapshots to detect
// whether the client or the server has outdated or mismatched files.
std::vector<PakSyncFinding> EvaluatePakSync(
	const std::vector<PakVersionSnapshot> &clientPaks,
	const std::vector<PakVersionSnapshot> &serverPaks,
	const PakManifest *manifest );

const char *PakSyncVerdictLabel( PakSyncVerdict verdict );
std::string FormatDosDate( std::uint32_t dosDate );
std::string FormatChecksumHex( std::int32_t checksum );

} // namespace fnql::dl

#endif // FNQL_DL_SOURCES_HPP
