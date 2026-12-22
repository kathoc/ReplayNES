// The library (start screen): the Continue card (the last session, resumed where it was), game
// cards from Documents/ROM with the game database's titles, sort / filter / favourites / recent
// (shared core: LibraryCatalog), search, the projects of a game, ROM import (document picker or
// the Files app: On My iPhone › ReplayNES › ROM).
// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI
import UIKit
import UniformTypeIdentifiers

struct LibraryView: View {
    @EnvironmentObject var model: AppModel
    @ObservedObject private var library = AppModel.shared.library
    @ObservedObject private var focus = LibraryFocus.shared
    @ObservedObject private var entitlements = Entitlements.shared
    @State private var query = ""
    @State private var importing = false
    @State private var projectsOf: LibraryROM?
    @Environment(\.horizontalSizeClass) private var sizeClass
    static let heroID = "libraryHero"
    static func rowID(_ r: Int) -> String { "libraryRow.\(r)" }

    var body: some View {
        NavigationStack {
            GeometryReader { geo in
                let columns = max(2, Int(geo.size.width / 170))
                ScrollViewReader { proxy in
                ScrollView {
                    VStack(alignment: .leading, spacing: 16) {
                        hero.id(LibraryView.heroID)
                        if let e = library.folderError ?? library.scanError {
                            Text(e).font(.footnote).foregroundStyle(.red)
                        }
                        let games = library.arranged(query: query)
                        if library.roms.isEmpty && !library.scanning {
                            emptyState
                        } else {
                            // Rows of `columns` cards (not a LazyVGrid): a row spans the width, so scrolling to the pad's
                            // focus (its row, LibraryView.rowID) moves the grid up and down only.
                            LazyVStack(spacing: 14) {
                                ForEach(0..<(games.count + columns - 1) / columns, id: \.self) { r in
                                HStack(alignment: .top, spacing: 12) {
                                ForEach(r * columns..<r * columns + columns, id: \.self) { i in
                                if games.indices.contains(i) {
                                    let rom = games[i]
                                    GameCard(rom: rom, favorite: library.isFavorite(rom), projects: library.projects(for: rom).count,
                                             focused: focus.index == i && !model.controllers.isEmpty,
                                             picture: ThumbnailStore.image(romSHA: rom.sha256))
                                        .accessibilityElement(children: .combine)
                                        .accessibilityIdentifier("gameCard.\(rom.relativePath)")
                                        .accessibilityAddTraits(.isButton)
                                        .accessibilityAddTraits(focus.index == i ? .isSelected : [])  // the pad's focus (UI tests)
                                        .onTapGesture { model.playFromLibrary(rom) }
                                        .contextMenu { cardMenu(rom) }
                                        .task(id: rom.sha256) {  // no picture yet: the ROM's frame 300, made in the background
                                            // (by SHA: a card can appear before its ROM is hashed)
                                            guard ThumbnailStore.image(romSHA: rom.sha256) == nil else { return }
                                            ThumbnailStore.requestRomPicture(path: rom.url.path, sha: rom.sha256) { [library] in
                                                library.objectWillChange.send()
                                            }
                                        }
                                        .frame(maxWidth: .infinity)
                                } else {
                                    Color.clear.frame(maxWidth: .infinity, maxHeight: 1)
                                }
                                }
                                }
                                .id(LibraryView.rowID(r))
                                }
                            }
                            .onAppear { focus.columns = columns }
                            .onChange(of: columns) { _, c in focus.columns = c }
                        }
                    }
                    .padding(.horizontal, 16)
                    // The last row clears the fade below (the mask's last 12 %; 72 points left it in the fade on a
                    // 13-inch iPad, where the pad's focus on it was hard to see).
                    .padding(.bottom, geo.size.height * 0.12 + 8)
                }
                // Which way it goes: the grid fades out at the bottom edge (a row cut there reads as
                // "more below") and the scroll indicator flashes when the library appears.
                .scrollIndicatorsFlash(onAppear: true)
                // The pad's focus stays in view: its row comes to the middle of the screen when the row changes (a
                // press of down past the screen's last row left it out of sight: the author's iPad, 538). Not the
                // least scroll (anchor nil): a card in the fade at the bottom edge counted as in view and stayed there.
                .onChange(of: focus.index) { _, i in
                    let games = library.arranged(query: query)
                    guard i < games.count else { return }
                    // The row (or the Continue card), centred: both span the width, so the grid does not move across
                    // (a card as the target moved it: with x 0 its leading edge went to the screen's edge).
                    let target = i < 0 ? LibraryView.heroID : LibraryView.rowID(i / max(1, columns))
                    withAnimation(.easeOut(duration: 0.15)) { proxy.scrollTo(target, anchor: .center) }
                }
                .mask(LinearGradient(stops: [.init(color: .black, location: 0), .init(color: .black, location: 0.88),
                                             .init(color: .black.opacity(0.15), location: 1)],
                                     startPoint: .top, endPoint: .bottom))
                }  // ScrollViewReader
            }
            .background(Color.black.ignoresSafeArea())
            .navigationTitle("ReplayNES")
            // Not .searchable: iPadOS's focus system put its field in focus on a controller's press, which opened the
            // keyboard (the author's iPad, no keyboard attached). LibrarySearchField cannot be focused by it; a tap edits it.
            .safeAreaInset(edge: .top, spacing: 0) {
                if sizeClass == .compact {
                    LibrarySearchField(text: $query, prompt: L("Search games"))
                        .frame(height: 36).padding(.horizontal, 16).padding(.vertical, 6)
                }
            }
            .onChange(of: query) { _, q in focus.query = q }
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    if sizeClass != .compact {
                        LibrarySearchField(text: $query, prompt: L("Search games")).frame(width: 300, height: 36)
                    }
                }
                ToolbarItem(placement: .topBarLeading) {
                    if model.status.hasSession {
                        Button { model.hideLibraryScreen() } label: { Label(L("Back to Game"), systemImage: "chevron.left") }
                            .accessibilityIdentifier("backToGame")
                    }
                }
                ToolbarItemGroup(placement: .topBarTrailing) {
                    sortMenu
                    Button { importing = true } label: { Image(systemName: "plus") }
                        .accessibilityLabel(L("Import ROMs"))
                        .accessibilityIdentifier("importROMs")
                    Menu {
                        Button { model.quickMenu.open(at: .display) } label: { Label(String(localized: "Settings"), systemImage: "gearshape") }
                            .accessibilityIdentifier("librarySettings")
                        Button { model.showUnlocks = true } label: { Label(L("Unlocks"), systemImage: "lock.open") }
                            .accessibilityIdentifier("libraryUnlocks")
                    } label: { Image(systemName: "ellipsis.circle") }
                    .accessibilityLabel(String(localized: "More"))
                    .accessibilityIdentifier("libraryMore")
                }
            }
            .fileImporter(isPresented: $importing, allowedContentTypes: RNProduct.isNES ? [.nesROM, .data] : [.data], allowsMultipleSelection: true) { result in
                if case .success(let urls) = result { model.importROMs(urls) }
            }
            .sheet(item: $projectsOf) { rom in ProjectsSheet(rom: rom) }
            .refreshable { library.refresh() }
        }
        .preferredColorScheme(.dark)
        .overlay {
            if model.quickMenu.isOpen {
                TouchQuickMenu(menu: model.quickMenu, monitor: model.input.controllerMonitor).ignoresSafeArea()
            }
        }
    }

    // MARK: Continue card

    /// The game's title as its library card shows it (the game list's name, e.g. an arcade set's), or the
    /// file name when the ROM is not in the library. Matched by the path under ROM/: the app's container
    /// path in a saved record changes when the app is reinstalled.
    private func gameTitle(romPath: String) -> String {
        let url = URL(fileURLWithPath: romPath)
        let rom = library.roms.first { romPath.hasSuffix("/" + RNF_LIBRARY_ROM_DIR + "/" + $0.relativePath) }
        return rom?.title ?? url.deletingPathExtension().lastPathComponent
    }

    @ViewBuilder
    private var hero: some View {
        if model.status.hasSession {
            HeroCard(title: String(localized: "Resume"), subtitle: gameTitle(romPath: model.status.romPath),
                     detail: Engine.timecode(forFrame: model.status.frame), image: nil, focused: focus.index < 0 && !model.controllers.isEmpty) {
                model.hideLibraryScreen()
            }
        } else if let r = model.pendingResume {
            HeroCard(title: L("Continue"), subtitle: gameTitle(romPath: r.romPath),
                     detail: (r.isTemp ? L("Temporary session") : URL(fileURLWithPath: r.projectPath).deletingPathExtension().lastPathComponent)
                        + " · " + Engine.timecode(forFrame: r.frame ?? 0),
                     image: model.continueThumbnail(), focused: focus.index < 0 && !model.controllers.isEmpty) {
                model.continueLast()
            }
        }
    }

    // MARK: sort / filter

    private var sortMenu: some View {
        Menu {
            Picker(L("Sort"), selection: Binding(get: { library.sort.rawValue }, set: { library.sort = rnf_library_sort(rawValue: $0) })) {
                ForEach(LibraryCatalog.sorts, id: \.rawValue) { s in Text(LibraryCatalog.name(s)).tag(s.rawValue) }
            }
            Picker(L("Show"), selection: Binding(get: { library.filter.rawValue }, set: { library.filter = rnf_library_filter(rawValue: $0) })) {
                ForEach(LibraryCatalog.filters, id: \.rawValue) { f in Text(LibraryCatalog.name(f)).tag(f.rawValue) }
            }
        } label: { Image(systemName: "arrow.up.arrow.down") }
        .accessibilityLabel(L("Sort"))
        .accessibilityIdentifier("librarySort")
    }

    @ViewBuilder
    private func cardMenu(_ rom: LibraryROM) -> some View {
        Button { model.playFromLibrary(rom) } label: {
            Label(entitlements.isUnlocked(.recording) ? L("Play (New Recording)") : L("Play"), systemImage: "play.fill")
        }
        if !library.projects(for: rom).isEmpty {
            Button { projectsOf = rom } label: { Label(L("Recordings…"), systemImage: "square.stack.3d.up") }
        }
        Button { library.toggleFavorite(rom) } label: {
            library.isFavorite(rom) ? Label(L("Remove from Favorites"), systemImage: "star.slash") : Label(L("Add to Favorites"), systemImage: "star")
        }
    }

    // MARK: empty library

    private var emptyState: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(L("No games yet")).font(.title3.weight(.semibold))
            Text(RNProduct.isNES
                 ? L("Put your .nes ROM files into Files › On My iPhone › %1$@ › ROM (from a Mac: Finder › your iPhone › Files › %2$@), or import them here.", RNProduct.name, RNProduct.name)
                 : L("Put your ROM zips (FinalBurn Neo set names) into Files › On My iPhone › %1$@ › ROM (from a Mac: Finder › your iPhone › Files › %2$@), or import them here.", RNProduct.name, RNProduct.name))
                .font(.subheadline).foregroundStyle(.secondary)
            HStack {
                Button { importing = true } label: { Label(L("Import ROMs"), systemImage: "square.and.arrow.down") }
                    .buttonStyle(.borderedProminent)
                // The ReplayNES Test Cartridge is an NES ROM: only the NES product offers it.
                if RNProduct.isNES {
                    Button { addTestCartridge() } label: { Label(L("Add Test Cartridge"), systemImage: "hammer") }
                        .buttonStyle(.bordered)
                        .accessibilityIdentifier("addTestCartridge")
                }
            }
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(RoundedRectangle(cornerRadius: 14).fill(Color.white.opacity(0.06)))
    }

    /// The ReplayNES Test Cartridge (tools/testcart, CC0; for trying the app without ROMs).
    private func addTestCartridge() {
        guard library.ensureFolders() else { return }
        let url = library.paths.roms.appendingPathComponent("ReplayNES Test Cartridge.nes")
        do { try Engine.writeTestCartridge(to: url) } catch { model.showError(L("Add Test Cartridge"), error.localizedDescription); return }
        library.refresh()
    }
}

struct HeroCard: View {
    let title: String
    let subtitle: String
    let detail: String
    let image: CGImage?
    let focused: Bool
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            HStack(spacing: 14) {
                Group {
                    if let image {
                        Image(decorative: image, scale: 1).resizable().interpolation(.none)
                    } else {
                        ZStack { Color.white.opacity(0.08); Image(systemName: "play.fill").font(.title) }
                    }
                }
                .aspectRatio(256.0 / 224.0, contentMode: .fit)
                .frame(height: 96)
                .clipShape(RoundedRectangle(cornerRadius: 8))
                VStack(alignment: .leading, spacing: 4) {
                    Text(title).font(.headline).foregroundStyle(Color(red: 1, green: 0.35, blue: 0.35))
                    Text(subtitle).font(.title3.weight(.semibold)).lineLimit(2)
                    Text(detail).font(.caption.monospacedDigit()).foregroundStyle(.secondary).lineLimit(1)
                }
                Spacer()
                Image(systemName: "chevron.right").foregroundStyle(.secondary)
            }
            .padding(12)
            .background(RoundedRectangle(cornerRadius: 14).fill(Color.white.opacity(0.08)))
            .overlay(RoundedRectangle(cornerRadius: 14).stroke(focused ? Color.white : .clear, lineWidth: 2))
        }
        .buttonStyle(.plain)
        .accessibilityIdentifier("heroCard")
    }
}

struct GameCard: View {
    let rom: LibraryROM
    let favorite: Bool
    let projects: Int
    let focused: Bool
    /// The ROM's picture, read by the list (an input: a picture made in the background redraws the card).
    var picture: CGImage? = nil

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            ZStack(alignment: .topTrailing) {
                Group {
                    if let img = picture {
                        Image(decorative: img, scale: 1).resizable().interpolation(.none)
                    } else {
                        ZStack {
                            LinearGradient(colors: [Color(hue: hue, saturation: 0.5, brightness: 0.45), Color(hue: hue, saturation: 0.6, brightness: 0.18)],
                                           startPoint: .topLeading, endPoint: .bottomTrailing)
                            Text(rom.title).font(.system(size: 15, weight: .bold)).multilineTextAlignment(.center).padding(8)
                                .foregroundStyle(.white.opacity(0.9)).lineLimit(3).minimumScaleFactor(0.7)
                        }
                    }
                }
                .aspectRatio(256.0 / 224.0, contentMode: .fit)
                .clipShape(RoundedRectangle(cornerRadius: 10))
                HStack(spacing: 4) {
                    if projects > 0 {
                        Label("\(projects)", systemImage: "square.stack.3d.up.fill").font(.system(size: 10, weight: .bold))
                            .padding(.horizontal, 5).padding(.vertical, 2).background(.black.opacity(0.6), in: Capsule())
                    }
                    if favorite { Image(systemName: "star.fill").foregroundStyle(.yellow).padding(4).background(.black.opacity(0.5), in: Circle()) }
                }
                .padding(5)
            }
            Text(rom.title).font(.system(size: 14, weight: .semibold)).lineLimit(1)
            Text(rom.byline.isEmpty ? rom.name : rom.byline).font(.caption).foregroundStyle(.secondary).lineLimit(1)
        }
        .padding(6)
        .background(RoundedRectangle(cornerRadius: 12).fill(focused ? Color.white.opacity(0.14) : .clear))
        .overlay(RoundedRectangle(cornerRadius: 12).stroke(focused ? Color.white : .clear, lineWidth: 2))
        .contentShape(Rectangle())
    }

    private var hue: Double { Double(abs(rom.name.hashValue % 360)) / 360 }
}

/// The projects (kept recordings) of one game.
struct ProjectsSheet: View {
    @EnvironmentObject var model: AppModel
    @Environment(\.dismiss) private var dismiss
    let rom: LibraryROM

    var body: some View {
        NavigationStack {
            List(model.library.projects(for: rom)) { p in
                Button {
                    dismiss()
                    model.continueProject(p.url)
                } label: {
                    HStack(spacing: 12) {
                        if let img = ThumbnailStore.image(project: p.url.path) {
                            Image(decorative: img, scale: 1).resizable().interpolation(.none).aspectRatio(256.0 / 224.0, contentMode: .fit)
                                .frame(height: 48).clipShape(RoundedRectangle(cornerRadius: 4))
                        }
                        VStack(alignment: .leading) {
                            Text(p.name).lineLimit(1)
                            Text(p.modified.formatted(date: .abbreviated, time: .shortened)).font(.caption).foregroundStyle(.secondary)
                        }
                    }
                }
            }
            .navigationTitle(rom.title)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .confirmationAction) { Button(String(localized: "Done")) { dismiss() } } }
        }
    }
}

// MARK: search field

/// The library's search field. iPadOS's focus system takes no part in it (canBecomeFocused, UIKit's single source of
/// truth for focus): with a game controller it put the system's search field in focus on the first press and the
/// keyboard opened (build 534 / 536 on the author's iPad: the D-pad, then "focus moved to UISearchBarTextField,
/// heading 0", then the keyboard; no keyboard attached). Touch editing does not go through focus.
final class UnfocusableSearchTextField: UISearchTextField {
    override var canBecomeFocused: Bool { false }
}

struct LibrarySearchField: UIViewRepresentable {
    @Binding var text: String
    let prompt: String

    func makeUIView(context: Context) -> UnfocusableSearchTextField {
        let f = UnfocusableSearchTextField()
        f.placeholder = prompt
        f.accessibilityIdentifier = "librarySearch"  // UI tests
        f.returnKeyType = .search
        f.autocorrectionType = .no
        f.clearButtonMode = .whileEditing
        f.delegate = context.coordinator
        f.addTarget(context.coordinator, action: #selector(Coordinator.changed(_:)), for: .editingChanged)
        f.setContentHuggingPriority(.defaultLow, for: .horizontal)
        f.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        return f
    }

    func updateUIView(_ f: UnfocusableSearchTextField, context: Context) {
        context.coordinator.text = $text
        if f.text != text { f.text = text }
    }

    func makeCoordinator() -> Coordinator { Coordinator(text: $text) }

    final class Coordinator: NSObject, UITextFieldDelegate {
        var text: Binding<String>
        init(text: Binding<String>) { self.text = text }
        @objc func changed(_ f: UITextField) { text.wrappedValue = f.text ?? "" }
        func textFieldShouldReturn(_ f: UITextField) -> Bool { f.resignFirstResponder(); return true }
    }
}
