/*
===========================================================================
Copyright (C) 2026 FnQL contributors

FnQL is free software; you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation; either version 2 of the License, or (at your option) any later
version.
===========================================================================
*/

#include "dl_sources.hpp"

#include <cassert>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

using namespace fnql::dl;

namespace {

void TestMirrorListAndSafety() {
	const std::vector<std::string> mirrors = ParseMirrorList(
		"https://cdn.example.com/q3, "
		"file:///etc/passwd; "
		"javascript:alert(1) | "
		"https://drive.google.com/drive/folders/1TfOkCCpBOeEzrW6TfvUKKbZ0p76L7zPL?usp=sharing\n"
		"https://cdn.example.com/q3 "
		"https://github.com/Bertzerker/FnQL" );

	assert( mirrors.size() == 3 );
	assert( mirrors[0] == "https://cdn.example.com/q3" );
	assert( mirrors[1] == "https://drive.google.com/drive/folders/1TfOkCCpBOeEzrW6TfvUKKbZ0p76L7zPL?usp=sharing" );
	assert( mirrors[2] == "https://github.com/Bertzerker/FnQL" );
}

void TestSourceClassification() {
	const MirrorSource gdriveFolder = ClassifyMirrorSource(
		"https://drive.google.com/drive/folders/1TfOkCCpBOeEzrW6TfvUKKbZ0p76L7zPL?usp=sharing" );
	assert( gdriveFolder.kind == SourceKind::GoogleDriveFolder );
	assert( gdriveFolder.driveId == "1TfOkCCpBOeEzrW6TfvUKKbZ0p76L7zPL" );

	const MirrorSource gdriveFile = ClassifyMirrorSource(
		"https://drive.google.com/file/d/1AbCdEfGhIjKlMnOpQrStUvWxYz012345/view?usp=sharing" );
	assert( gdriveFile.kind == SourceKind::GoogleDriveFile );
	assert( gdriveFile.driveId == "1AbCdEfGhIjKlMnOpQrStUvWxYz012345" );

	const MirrorSource ghRepo = ClassifyMirrorSource( "https://github.com/Bertzerker/AfterLive-Paks.git" );
	assert( ghRepo.kind == SourceKind::GitHubRepo );
	assert( ghRepo.owner == "Bertzerker" );
	assert( ghRepo.repo == "AfterLive-Paks" );
	assert( ghRepo.branch.empty() );

	const MirrorSource ghTree = ClassifyMirrorSource(
		"https://github.com/Bertzerker/AfterLive-Paks/tree/release-2026/paks" );
	assert( ghTree.kind == SourceKind::GitHubRepo );
	assert( ghTree.branch == "release-2026" );
	assert( ghTree.subPath == "paks" );

	const MirrorSource ghRel = ClassifyMirrorSource(
		"https://github.com/Bertzerker/AfterLive-Paks/releases/latest" );
	assert( ghRel.kind == SourceKind::GitHubReleases );
	assert( ghRel.branch == "latest" );

	const MirrorSource manifest = ClassifyMirrorSource(
		"https://cdn.example.com/afterlive/fnql-manifest.json" );
	assert( manifest.kind == SourceKind::ManifestJson );
}

void TestGoogleDriveHtmlAndConfirmParsers() {
	const std::string embeddedHtml = R"HTML(
		<div class="flip-entries">
			<div class="flip-entry" id="entry-1FolderSubId12345">
				<div class="flip-entry-info"><a href="https://drive.google.com/drive/folders/1FolderSubId12345">
					<div class="flip-entry-title">afterlive</div>
				</a></div>
			</div>
			<div class="flip-entry" id="entry-1MapFileId6789012">
				<div class="flip-entry-info"><a href="https://drive.google.com/file/d/1MapFileId6789012/view">
					<div class="flip-entry-title">afterlive-ui.pk3</div>
				</a></div>
			</div>
		</div>
	)HTML";

	const std::vector<DriveEntry> entries = ParseGoogleDriveFolderHtml( embeddedHtml );
	assert( entries.size() == 2 );
	assert( entries[0].id == "1FolderSubId12345" && entries[0].name == "afterlive" && entries[0].isFolder );
	assert( entries[1].id == "1MapFileId6789012" && entries[1].name == "afterlive-ui.pk3" && !entries[1].isFolder );

	// Fallback AF_initDataCallback array format
	const std::string fallbackHtml =
		R"HTML(["1AbCdEf123456789",["1TfOkCCpBOeEzrW6TfvUKKbZ0p76L7zPL"],"q3lod.pk3","application/octet-stream"])HTML";
	const std::vector<DriveEntry> fallbackEntries = ParseGoogleDriveFolderHtml( fallbackHtml );
	assert( fallbackEntries.size() == 1 );
	assert( fallbackEntries[0].id == "1AbCdEf123456789" );
	assert( fallbackEntries[0].name == "q3lod.pk3" );
	assert( !fallbackEntries[0].isFolder );

	// Virus scan confirmation HTML form
	const std::string confirmHtml = R"HTML(
		<!DOCTYPE html><html><body>
		<form id="download-form" action="https://drive.usercontent.google.com/download" method="get">
			<input type="hidden" name="id" value="1AbCdEf123456789">
			<input type="hidden" name="export" value="download">
			<input type="hidden" name="confirm" value="t">
			<input type="hidden" name="uuid" value="abcd-1234">
		</form>
		</body></html>
	)HTML";
	const std::string confirmedUrl = ExtractGoogleDriveConfirmUrl(
		confirmHtml, "https://drive.google.com/uc?id=1AbCdEf123456789&export=download" );
	assert( confirmedUrl ==
		"https://drive.usercontent.google.com/download?id=1AbCdEf123456789&export=download&confirm=t&uuid=abcd-1234" );
}

void TestCandidateUrlExpansion() {
	std::unordered_map<std::string, std::vector<DriveEntry>> cache;
	cache["1TfOkCCpBOeEzrW6TfvUKKbZ0p76L7zPL"] = {
		{ "1SubAfterliveId99", "afterlive", true }
	};
	cache["1SubAfterliveId99"] = {
		{ "1UiPk3FileId88888", "afterlive-ui.pk3", false }
	};

	const std::vector<std::string> mirrors = {
		"https://drive.google.com/drive/folders/1TfOkCCpBOeEzrW6TfvUKKbZ0p76L7zPL?usp=sharing",
		"https://github.com/Bertzerker/AfterLive-Paks",
		"https://cdn.example.com/fnql"
	};

	const std::vector<std::string> urls = BuildCandidateUrlsForFile(
		"afterlive/afterlive-ui.pk3", mirrors, cache, nullptr );

	auto contains = [&]( std::string_view needle ) {
		for ( const std::string &u : urls ) {
			if ( u == needle ) {
				return true;
			}
		}
		return false;
	};

	assert( contains( "https://drive.usercontent.google.com/download?id=1UiPk3FileId88888&export=download&confirm=t" ) );
	assert( contains( "https://raw.githubusercontent.com/Bertzerker/AfterLive-Paks/main/afterlive/afterlive-ui.pk3" ) );
	assert( contains( "https://media.githubusercontent.com/media/Bertzerker/AfterLive-Paks/main/afterlive/afterlive-ui.pk3" ) );
	assert( contains( "https://github.com/Bertzerker/AfterLive-Paks/releases/latest/download/afterlive-ui.pk3" ) );
	assert( contains( "https://cdn.example.com/fnql/afterlive/afterlive-ui.pk3" ) );
	assert( contains( "https://cdn.example.com/fnql/afterlive-ui.pk3" ) );

	// Reject traversal paths
	assert( BuildCandidateUrlsForFile( "../secret.pk3", mirrors, cache, nullptr ).empty() );
	assert( IsGitLfsPointer( "version https://git-lfs.github.com/spec/v1\noid sha256:abc\nsize 123\n" ) );
}

void TestManifestAndOutdatedDetection() {
	const std::string manifestJson = R"JSON({
		"schema": 1,
		"generated_at": "2026-12-11T23:00:00Z",
		"mirrors": [
			"https://drive.google.com/drive/folders/1TfOkCCpBOeEzrW6TfvUKKbZ0p76L7zPL?usp=sharing"
		],
		"paks": [
			{
				"name": "afterlive/afterlive-ui.pk3",
				"checksum": 1001,
				"size": 25276,
				"dos_date": 1532945600,
				"gdrive_id": "1UiPk3FileId88888"
			},
			{
				"name": "afterlive/map-warpath.pk3",
				"checksum_hex": "0x000007d2",
				"size": 1048576,
				"dos_date": 1532945600
			},
			{
				"name": "afterlive/models.pk3",
				"checksum": 3003,
				"dos_date": 1532945600
			}
		]
	})JSON";

	PakManifest manifest;
	assert( ParsePakManifestJson( manifestJson, manifest ) );
	assert( manifest.paks.size() == 3 );
	assert( manifest.paks[1].checksum == 0x7d2 );

	// Case 1: With manifest — detect server outdated on afterlive-ui.pk3, client outdated on map-warpath.pk3, client missing on models.pk3
	const std::vector<PakVersionSnapshot> clientPaks = {
		{ "afterlive/afterlive-ui.pk3", 1001, 1532945600, true },
		{ "afterlive/map-warpath.pk3", 999, 1500000000, true }
	};
	const std::vector<PakVersionSnapshot> serverPaks = {
		{ "afterlive/afterlive-ui.pk3", 500, 1500000000, true },
		{ "afterlive/map-warpath.pk3", 0x7d2, 1532945600, true },
		{ "afterlive/models.pk3", 3003, 1532945600, true }
	};

	const std::vector<PakSyncFinding> findings = EvaluatePakSync( clientPaks, serverPaks, &manifest );
	auto findByName = [&]( const std::string &name ) -> const PakSyncFinding * {
		for ( const PakSyncFinding &f : findings ) {
			if ( f.name == name ) return &f;
		}
		return nullptr;
	};

	const PakSyncFinding *ui = findByName( "afterlive/afterlive-ui.pk3" );
	assert( ui && ui->verdict == PakSyncVerdict::ServerOutdated );

	const PakSyncFinding *map = findByName( "afterlive/map-warpath.pk3" );
	assert( map && map->verdict == PakSyncVerdict::ClientOutdated );

	const PakSyncFinding *models = findByName( "afterlive/models.pk3" );
	assert( models && models->verdict == PakSyncVerdict::ClientMissing );

	// Case 2: Without manifest — dosDate comparison still tells client vs server apart!
	const std::vector<PakSyncFinding> peerFindings = EvaluatePakSync( clientPaks, serverPaks, nullptr );
	for ( const PakSyncFinding &f : peerFindings ) {
		if ( f.name == "afterlive/afterlive-ui.pk3" ) {
			assert( f.verdict == PakSyncVerdict::ServerOutdated );
		} else if ( f.name == "afterlive/map-warpath.pk3" ) {
			assert( f.verdict == PakSyncVerdict::ClientOutdated );
		} else if ( f.name == "afterlive/models.pk3" ) {
			assert( f.verdict == PakSyncVerdict::ClientMissing );
		}
	}
}

} // namespace

int main() {
	TestMirrorListAndSafety();
	TestSourceClassification();
	TestGoogleDriveHtmlAndConfirmParsers();
	TestCandidateUrlExpansion();
	TestManifestAndOutdatedDetection();
	std::printf( "dl_sources_tests: all assertions passed\n" );
	return 0;
}
