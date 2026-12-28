#include <anno/ui/i18n.hpp>

#include <algorithm>
#include <atomic>
#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unordered_map>

namespace anno::ui {
namespace {

std::uint8_t language_from_env();
/// The tools that never call set_active_language() follow OPEN1503_LANG.
std::atomic<std::uint8_t> g_active_lang{language_from_env()};

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

const std::unordered_map<std::string_view, std::string_view>& german_table() {
    static const std::unordered_map<std::string_view, std::string_view> kMap = {
        // --- Main Menu & Startup Modal ---
        {"MAIN MENU", "HAUPTMENÜ"},
        {"WORLD PREVIEW", "WELTVORSCHAU"},
        {"Governor:", "Gouverneur:"},
        {"Enter your name...", "Name eingeben..."},
        {"New Endless Game (Enhanced)", "Neues Endlosspiel (Enhanced)"},
        {"Multiplayer (LAN / Direct IP)", "Mehrspieler (LAN / Direkt-IP)"},
        {"Scenarios & Campaigns", "Szenarien & Kampagnen"},
        {"Continue", "Fortsetzen"},
        {"Load Saved Game", "Spielstand laden"},
        {"Graphics, Water & Audio Settings", "Grafik-, Wasser- & Audio-Einstellungen"},
        {"Exit to Desktop", "Spiel beenden"},
        {"WELCOME TO OPEN1503", "WILLKOMMEN BEI OPEN1503"},
        {"Enter your Governor name (editable anytime in Main Menu",
         "Gouverneursnamen eingeben (jederzeit im Hauptmenü"},
        {"or Multiplayer Lobby):", "oder in der Mehrspieler-Lobby änderbar):"},
        {"Confirm Name", "Namen bestätigen"},
        {"Use Default", "Standard"},
        {"THE NEW WORLD  -  ENHANCED EDITION", "DIE NEUE WELT  -  ENHANCED EDITION"},
        {"OPEN1503 Enhanced Edition  |  Source: ", "OPEN1503 Enhanced Edition  |  Quelle: "},
        {"  |  Source: ", "  |  Quelle: "},
        {"Enhanced Water + Lockstep MP", "Verbessertes Wasser + Lockstep-MP"},
        {"Click or press Esc to skip", "Klicken oder Esc dr\xC3\xBC""cken zum \xC3\x9C""berspringen"},

        // --- Singleplayer Endless Setup ---
        {"NEW ENDLESS GAME SETUP", "NEUES ENDLOSSPIEL EINRICHTEN"},
        {"Banner Colour (Required):", "Wappenfarbe (Pflicht):"},
        {"Total Parties (1-12):", "Parteien (1-12):"},
        {"World Size:", "Weltgröße:"},
        {"Island Size:", "Inselgröße:"},
        {"Island Density:", "Inseldichte:"},
        {"Resources:", "Rohstoffe:"},
        {"Fleet Start Mode:", "Flotten-Startmodus:"},
        {"Pirates:", "Piraten:"},
        {"Starting Treasury:", "Startkapital:"},
        {"World Seed:", "Welt-Seed:"},
        {"Small", "Klein"},
        {"Medium", "Mittel"},
        {"Large", "Groß"},
        {"Huge", "Riesig"},
        {"Huge (Mega)", "Riesig (Mega)"},
        {"Scarce", "Knapp"},
        {"Regular (HE)", "Normal (HE)"},
        {"Plenty", "Reichlich"},
        {"Few", "Wenig"},
        {"Normal", "Normal"},
        {"Many", "Viele"},
        {"Together (Fleet)", "Gemeinsam (Flotte)"},
        {"Spread (Islands)", "Verteilt (Inseln)"},
        {"Off", "Aus"},
        {"Active (Mild)", "Aktiv (Mild)"},
        {"Aggressive", "Aggressiv"},
        {"Enhanced Gameplay Mode", "Enhanced-Spielmodus"},
        {"Enhanced Water Graphics", "Verbesserte Wassergrafik"},
        {"AI:", "KI:"},
        {"Improved", "Verbessert"},
        {"Classic", "Klassisch"},
        {"AI Gold Bonus (Subsidy)", "KI-Goldbonus (Zuschuss)"},
        {"AI Bonus", "KI-Bonus"},
        {"Sandbox Test Mode (10,000,000 Gold + 5,000t of Every Good)",
         "Sandbox-Testmodus (10.000.000 Gold + 5.000t jeder Ware)"},
        {"< Back", "< Zurück"},
        {"Set Sail! (Start)", "Segel setzen! (Start)"},
        {"Select Banner Colour First", "Zuerst Wappenfarbe wählen"},

        // --- Scenario Browser & Load Game ---
        {"SCENARIOS & HISTORY EDITION MAPS", "SZENARIEN & HISTORY-EDITION-KARTEN"},
        {"No .sze scenarios found in game directory.",
         "Keine .sze-Szenarien im Spielverzeichnis gefunden."},
        {"Enable Enhanced Rules (Living Economy + AI)",
         "Enhanced-Regeln aktivieren (Wirtschaft + KI)"},
        {"Play Scenario", "Szenario starten"},
        {"LOAD SAVED GAME", "SPIELSTAND LADEN"},
        {"No saved games in saves/ folder yet.",
         "Noch keine Spielstände im Ordner saves/ vorhanden."},
        {"Load", "Laden"},

        // --- Multiplayer Home & Lobby ---
        {"MULTIPLAYER  -  LAN & DIRECT IP (UDP LOCKSTEP)",
         "MEHRSPIELER  -  LAN & DIREKT-IP (UDP-LOCKSTEP)"},
        {"Host New Match", "Neue Partie hosten"},
        {"HOST A NEW MATCH", "NEUE PARTIE HOSTEN"},
        {"JOIN BY DIRECT IP", "PER DIREKT-IP BEITRETEN"},
        {"LOCAL NETWORK (LAN) GAMES", "LOKALES NETZWERK (LAN)-PARTIEN"},
        {"Join Direct IP", "Direkt-IP beitreten"},
        {"Copy IP", "IP kopieren"},
        {"Paste", "Einfügen"},
        {"Refresh LAN", "LAN aktualisieren"},
        {"Refresh", "Aktualisieren"},
        {"Join IP", "IP beitreten"},
        {"Join", "Beitreten"},
        {"Governor Name:", "Gouverneur-Name:"},
        {"Your Name:", "Dein Name:"},
        {"UDP Port:", "UDP-Port:"},
        {"Host IP / Address:", "Host-IP / Adresse:"},
        {"Seats (2-12):", "Plätze (2-12):"},
        {"World & Map", "Welt & Karte"},
        {"Rules & Gameplay", "Regeln & Spiel"},
        {"MATCH & WORLD SETTINGS", "PARTIE- & WELTEINSTELLUNGEN"},
        {"PLAYERS & SEATS", "SPIELER & PLÄTZE"},
        {"HOST CONTROLS", "HOST-STEUERUNG"},
        {"VIEW ONLY", "NUR ANSICHT"},
        {"Pick Colour", "Farbe wählen"},
        {"Random", "Zufall"},
        {"Max Seats", "Max. Plätze"},
        {"World Size", "Weltgröße"},
        {"Island Size", "Inselgröße"},
        {"Island Density", "Inseldichte"},
        {"Resources", "Rohstoffe"},
        {"Fleet Start", "Flottenstart"},
        {"World Seed", "Welt-Seed"},
        {"Pirates", "Piraten"},
        {"Starting Treasury", "Startkapital"},
        {"Ruleset", "Regelwerk"},
        {"AI Behaviour", "KI-Verhalten"},
        {"AI Gold Bonus", "KI-Goldbonus"},
        {"Any-Side Roads", "Straßen an jeder Seite"},
        {"Allow La Golondrina", "La Golondrina erlauben"},
        {"Allow La Golondrina construction", "Bau der La Golondrina erlauben"},
        {"Fast, lightly armed trader for long routes.", "Schnelles, leicht bewaffnetes Handelsschiff für lange Routen."},
        {"Host only", "Nur Host"},
        {"Join-In-Progress", "Beitritt (JIP)"},
        {"Sandbox Mode", "Sandbox-Modus"},
        {"Apply", "Übernehmen"},
        {"Send", "Senden"},
        {"Launch Match!", "Partie starten!"},
        {"Mark Ready", "Bereit melden"},
        {"Ready! (Click to Unready)", "Bereit! (Aufheben)"},
        {"Human", "Mensch"},
        {"AI Opponent", "KI-Gegner"},
        {"Open Slot", "Offener Platz"},
        {"Ready", "Bereit"},
        {"Not Ready", "Nicht bereit"},
        {"Start Match", "Partie starten"},
        {"Leave Lobby", "Lobby verlassen"},

        // --- In-Game Menu & Settings ---
        {"OPEN 1503  -  IN-GAME MENU", "OPEN 1503  -  SPIELMENÜ"},
        {"OPEN 1503  -  SETTINGS", "OPEN 1503  -  EINSTELLUNGEN"},
        {"Game", "Spiel"},
        {"Save / Load", "Spielstand"},
        {"Multiplayer", "Mehrspieler"},
        {"Water / Gfx", "Wasser / Grafik"},
        {"Audio", "Audio"},
        {"Controls", "Steuerung"},
        {"Resume Game (Esc)", "Spiel fortsetzen (Esc)"},
        {"Quick Save (F10)", "Schnellspeichern (F10)"},
        {"Quick Load (F9)", "Schnellladen (F9)"},
        {"Speed:", "Tempo:"},
        {"Pause (P)", "Pause (P)"},
        {"Paused", "Pausiert"},
        {"Return to Main Menu", "Zurück zum Hauptmenü"},
        {"Save Slot Name:", "Spielstand-Name:"},
        {"Save Now", "Speichern"},
        {"Confirm Overwrite", "Überschreiben"},
        {"Cancel", "Abbrechen"},
        {"Existing Saves (click row to select slot):",
         "Vorhandene Spielstände (Zeile anklicken zum Auswählen):"},
        {"No saves found yet.", "Noch keine Spielstände vorhanden."},
        {"Not currently in a multiplayer match.", "Derzeit nicht in einer Mehrspieler-Partie."},
        {"Return to the Main Menu -> Multiplayer to host or join a LAN/IP game.",
         "Über Hauptmenü -> Mehrspieler eine LAN-/IP-Partie hosten oder beitreten."},
        {"Open Multiplayer Lobby", "Mehrspieler-Lobby öffnen"},
        {"Disconnect Match", "Verbindung trennen"},
        {"Enhanced Water Graphics (Real-Time Waves, Breakers & Sun Sparkle)",
         "Verbesserte Wassergrafik (Echtzeit-Wellen, Brandung & Sonnenglitzern)"},
        {"GPU Coastal Wave Simulation (Shallow-Water Solver)",
         "GPU-Küstenwellensimulation (Flachwasser-Löser)"},
        {"Enhanced Flowing Rivers & Rapids", "Verbesserte Flüsse & Stromschnellen"},
        {"River Flow Speed:", "Flusstempo:"},
        {"Interface Scale:", "UI-Skalierung:"},
        {"Fullscreen Window", "Vollbildfenster"},
        {"Log Drawing Times", "Zeichenzeiten protokollieren"},
        {"Show FPS & Telemetry", "FPS & Telemetrie anzeigen"},
        {"Show Road Connection Markers on Buildings",
         "Straßenanschlusspunkte an Gebäuden anzeigen"},
        {"Any-Side Building Road Access (Production Buildings)",
         "Straßenanschluss an jeder Gebäudeseite (Betriebe)"},
        {"Any-Side Road Access", "Straßen an jeder Seite"},
        {"Language:", "Sprache:"},
        {"Ragdoll Physics for Soldiers & Ships", "Ragdoll-Physik für Soldaten & Schiffe"},
        {"Blood & Gore", "Blut & Gore"},
        {"Wildlife:", "Wildtiere:"},
        {"Wildlife Density:", "Wildtier-Dichte:"},
        {"Wildlife", "Wildtiere"},
        {"Less", "Weniger"},
        {"Faithful", "Original"},
        {"More", "Mehr"},
        {"Lush", "Reichlich"},
        {"(Main Menu only)", "(Nur Hauptmenü)"},
        {"Mute All Audio", "Ton stummschalten"},
        {"Master Volume:", "Gesamtlautstärke:"},
        {"Music Volume:", "Musiklautstärke:"},
        {"Sound Effects (SFX):", "Soundeffekte (SFX):"},
        {"Speech & Voices:", "Sprache & Stimmen:"},
        {"Close (Esc)", "Schließen (Esc)"},
        {"Close (F2/Tab)", "Schließen (F2/Tab)"},
        {"Close", "Schließen"},

        // --- Controls Reference ---
        {"Camera & View", "Kamera & Ansicht"},
        {"Build & Economy", "Bau & Wirtschaft"},
        {"Units & Ships", "Einheiten & Schiffe"},
        {"Game & Speed", "Spiel & Tempo"},
        {"Hotkey Reference (F1 to toggle  |  Esc to close)",
         "Tastenbelegung (F1 zum Umschalten  |  Esc zum Schließen)"},
        {"Camera Pan:         WASD / Arrow Keys / Right-Mouse Drag / Minimap",
         "Kamera bewegen:     WASD / Pfeiltasten / Rechtsklick ziehen / Minikarte"},
        {"Smooth Zoom:        Mouse Wheel  (+ / - / Home to reset)",
         "Stufenloser Zoom:   Mausrad  (+ / - / Pos1 zum Zurücksetzen)"},
        {"Construction Menu:  B  (8 Categories, Drag Roads/Fields/Houses)",
         "Baumenü:            B  (8 Kategorien, Straßen/Felder/Häuser ziehen)"},
        {"Demolish Tool:      X  (Click building/road, or Drag area for roads/crops/trees)",
         "Abriss-Werkzeug:    X  (Klick auf Gebäude/Straße oder Bereich ziehen)"},
        {"Auto-Fill Fields:   F  (Select Farm/Forester/Plantation -> auto-plant crops/trees)",
         "Felder anlegen:     F  (Farm/Forsthaus/Plantage wählen -> automatisch pflanzen)"},
        {"Scout & Pack Mule:  G  (Land/Board Ship)  |  M (Scout Markthaus)  |  RClick Prospect",
         "Kundschafter:       G  (Anlanden/An Bord)  |  M (Markthaus)  |  RKlick Prospektion"},
        {"Rotate Building:    R / , / . / Middle Click  |  Rotate Map: Q / E",
         "Gebäude drehen:     R / , / . / Mittelklick  |  Karte drehen: Q / E"},
        {"Pause / Speed:      P (Pause), F5 (1x), F6 (2x), F7 (4x), F8 (8x)",
         "Pause / Tempo:      P (Pause), F5 (1x), F6 (2x), F7 (4x), F8 (8x)"},
        {"Kontor / Shipyard:  K  (Goods, Buy/Sell, 4 Ship Classes & Scouts)",
         "Kontor / Werft:     K  (Waren, Kauf/Verkauf, Schiffe & Kundschafter)"},
        {"Trade Route Editor: T  (Multi-Stop Ports, Load/Unload & Pause/Resume)",
         "Handelsrouten:      T  (Häfen, Ein-/Ausladen & Pause/Fortsetzen)"},
        {"Research / Log:     U (School & University Tech Tree)  |  L (Chronicle)",
         "Forschung / Log:    U (Schule & Hochschule)  |  L (Chronik)"},
        {"Diplomacy / Stats:  F11 (Treaties & Tribute)  |  F2 / Tab (Detailed Statistics)",
         "Diplomatie / Stat.: F11 (Verträge & Tribut)  |  F2 / Tab (Statistiken)"},
        {"Display / Debug:    F1 (Hotkeys)  |  Shift+F1 (FPS)  |  F3 (Water)  |  F12 (Sandbox)",
         "Anzeige / Debug:    F1 (Tasten)  |  Umschalt+F1 (FPS)  |  F3 (Wasser)  |  F12 (Sandbox)"},
        {"Multiplayer Chat:   Enter   |   Quick Save / Load: F10 / F9   |   Menu: Esc",
         "Mehrspieler-Chat:   Enter   |   Schnellsp./Laden: F10 / F9   |   Menü: Esc"},

        // --- F2 Statistics Panel ---
        {"EMPIRE STATISTICS  -  STORAGE, PREDICTIONS & FINANCES (F2 / TAB)",
         "REICHSSTATISTIK  -  LAGER, PROGNOSEN & FINANZEN (F2 / TAB)"},
        {"Collecting history...", "Sammle Verlauf..."},
        {"Now", "Jetzt"},
        {"Scope:", "Bereich:"},
        {"All Islands", "Alle Inseln"},
        {"Predict:", "Prognose:"},
        {"Goods & Forecast", "Waren & Prognose"},
        {"Finances", "Finanzen"},
        {"Population", "Bevölkerung"},
        {"Production Chains", "Produktionsketten"},
        {"Fleet & Routes", "Flotte & Routen"},
        {"Sort: Deficit", "Sort: Defizit"},
        {"Sort: Stock", "Sort: Bestand"},
        {"Sort: Name", "Sort: Name"},
        {"Sort: Prod", "Sort: Prod."},
        {"Sort: Cons", "Sort: Verbr."},
        {"Sort: Forecast", "Sort: Progn."},
        {"Sort: Projected", "Sort: Ziel"},
        {"Sort: Status", "Sort: Status"},
        {"Filter: Active Flow", "Filter: Aktiv"},
        {"Filter: All Goods", "Filter: Alle Waren"},
        {"CIVILIZATION TIER (Click to inspect houses)   HOUSES   RESIDENTS    HAPPINESS       TOP UNMET NEED",
         "ZIVILISATIONSSTUFE (Klick für Häuser)        HÄUSER   BEWOHNER     ZUFRIEDENH.     FEHLENDER BEDARF"},
        {"No houses", "Keine Häuser"},
        {"All needs met", "Alle Bedürfnisse erfüllt"},
        {"Low happy", "Unzufrieden"},
        {"GOOD", "WARE"},
        {"STOCK / CAP", "BESTAND / MAX"},
        {"LIVE/m", "NETTO/m"},
        {"PROD/m", "PROD/m"},
        {"CONS/m", "VERBR/m"},
        {"PROJ", "PROG"},
        {"STATUS", "STATUS"},
        {"Found a settlement to track live island storage & predictions.",
         "Gründen Sie eine Siedlung für Lager- & Prognosedaten."},
        {"LIVE INCOME", "EINNAHMEN"},
        {"LIVE EXPENSES", "AUSGABEN"},
        {"Fleet & units in empire only", "Flotte & Einheiten nur im Reich"},
        {"Empire debt limit reached", "Schuldenlimit erreicht"},
        {"Empire cash flow stable or up", "Bilanz stabil oder steigend"},
        {"ISLAND / CITY", "INSEL / STADT"},
        {"POP", "EINW"},
        {"CAP", "MAX"},
        {"HAPPY", "ZUFR"},
        {"SALES", "VERK"},
        {"TRADE", "HANDEL"},
        {"CIVIL", "ZIVIL"},
        {"MILIT", "MILIT"},
        {"NET/m", "NETTO/m"},
        {"EMPIRE TOTAL", "REICH GESAMT"},
        {"Incl. fleet & units", "Inkl. Flotte & Truppen"},
        {"Every house in this tier has all needs & service ranges met!",
         "Alle Häuser dieser Stufe sind vollständig versorgt!"},
        {"Houses in need (click a house to jump camera directly to it):",
         "Unterversorgte Häuser (anklicken zum Hinspringen):"},
        {"[Jump ->]", "[Zeigen ->]"},
        {"BUILDING TYPE", "GEBÄUDETYP"},
        {"CNT", "ANZ"},
        {"ACT", "AKT"},
        {"PAU", "PAU"},
        {"NO-IN", "OHNE"},
        {"FULL", "VOLL"},
        {"EFF%", "EFF%"},
        {"UPKEEP", "KOSTEN"},
        {"OUTPUT/m", "AUSSTOSS/m"},
        {"SHIP", "SCHIFF"},
        {"CALLING HERE", "LÄUFT HIER AN"},
        {"HP", "LP"},
        {"CARGO / CAP", "LADUNG / MAX"},
        {"ROUTE STATUS", "ROUTENSTATUS"},
        {"CYC", "ZYK"},
        {"STOPS", "HALTE"},
        {"No ships in fleet.", "Keine Schiffe in der Flotte."},
        {"No routes call at this settlement.", "Keine Handelsroute läuft diese Siedlung an."},

        // --- Overlays & Custom HUD Chrome ---
        {"Stats (F2)", "Statistik (F2)"},
        {"Hover to see build costs", "Mauszeiger für Baukosten"},
        {"Hold a building for its costs", "Gebäude halten: Baukosten"},
        {"Empire", "Reich"},
        {"City Info", "Stadtinfo"},
        {"Settlement", "Siedlung"},
        {"Small Shipyard", "Kleine Werft"},
        {"Large Shipyard", "Große Werft"},
        {"Low", "Niedrig"},
        {"Norm", "Normal"},
        {"High", "Hoch"},
        {"Full", "Voll"},
        {"Tavern stock", "Schankvorrat"},
        {"Open Shipyard", "Werft öffnen"},
        {"Recruit Troops", "Truppen ausheben"},
        {"Open Research", "Forschung öffnen"},
        {"Pack Cargo", "Gepäck"},
        {"Board Ship (G)", "An Bord gehen (G)"},
        {"Walk near hills to prospect", "Nahe Hügeln nach Erzen suchen"},
        {"Dismiss", "Auflösen"},
        {"Scout Orders", "Kundschafter-Befehle"},
        {"RClick hills: Prospect", "RKlick Hügel: Prospektion"},
        {"M: Build Market House", "M: Markthaus errichten"},
        {"G: Board nearby ship", "G: Schiff in Nähe betreten"},
        {"Sell Goods", "Waren verkaufen"},
        {"Buy Goods", "Waren kaufen"},
        {"Unarmed (0)", "Unbewaffnet (0)"},
        {"No cannons", "Keine Kanonen"},
        {"Stop / Patrol", "Stopp / Patrouille"},
        {"Click to repair at Shipyard", "Klick zum Reparieren an Werft"},
        {"Sail near a Shipyard to repair", "Für Reparatur an Werft segeln"},
        {"Sail near own or", "Nahe eigenem oder"},
        {"trade-partner Kontor", "Handelspartner-Kontor"},
        {"New entry", "Neuer Eintrag"},
        {"Click icon to edit", "Symbol klicken zum Bearbeiten"},
        {"No offers available", "Keine Angebote verfügbar"},
        {"Click basket to cancel", "Korb klicken zum Abbrechen"},
        {"Small Trader", "Kleines Handelsschiff"},
        {"Medium Trader", "Mittleres Handelsschiff"},
        {"Large Trader", "Großes Handelsschiff"},
        {"Small Warship", "Kleines Kriegsschiff"},
        {"Medium Warship", "Mittleres Kriegsschiff"},
        {"Large Warship", "Großes Kriegsschiff"},
        {"Double-click to rename ship", "Doppelklick zum Umbenennen des Schiffs"},
        {"Double-click to rename settlement", "Doppelklick zum Umbenennen der Siedlung"},
        {"Ship construction in progress", "Schiffbau im Gange"},
        {"Commission staged ship", "Ausgewähltes Schiff bauen"},
        {"Cancel construction and refund resources",
         "Bau abbrechen und Rohstoffe erstatten"},
        {"Clear staged ship order", "Schiffauswahl zurücksetzen"},
        {"Low market prices for this city: less revenue, happier citizens (+1 mood)",
         "Niedrige Marktpreise für diese Stadt: weniger Einnahmen, zufriedenere Bewohner (+1 Stimmung)"},
        {"Normal market prices for this city: balanced revenue and citizen mood",
         "Normale Marktpreise für diese Stadt: ausgewogene Einnahmen und Zufriedenheit"},
        {"High market prices for this city: more revenue, unhappier citizens (-1 mood)",
         "Hohe Marktpreise für diese Stadt: mehr Einnahmen, unzufriedenere Bewohner (-1 Stimmung)"},
        {"Low market prices for this city (lower stall revenue)",
         "Niedrige Marktpreise für diese Stadt (geringere Einnahmen)"},
        {"Normal market prices for this city (standard Anno 1503 prices)",
         "Normale Marktpreise für diese Stadt (Standardpreise)"},
        {"High market prices for this city (maximum stall revenue)",
         "Hohe Marktpreise für diese Stadt (maximale Einnahmen)"},
        {"Resume all production", "Produktion fortsetzen"},
        {"Pause all production", "Produktion pausieren"},
        {"Running", "Aktiv"},
        {"Failed", "Fehler"},
        {"Idle", "Inaktiv"},
        {"Active", "Aktiv"},
        {"Inactive", "Inaktiv"},
        {"Missing Input", "Rohstoff fehlt"},
        {"On fire!", "Brennt!"},
        {"Needs grass pasture", "Weideland (Gras) fehlt"},
        {"Needs pasture", "Braucht Weide"},
        {"Needs potatoes", "Braucht Kartoffeln"},
        {"Needs potatoes / grass", "Braucht Kartoffeln / Gras"},
        {"Needs quarry", "Braucht Steinbruch"},
        {"Needs trees", "Braucht B\xC3\xA4ume"},
        {"Needs ripe crops", "Braucht reife Felder"},
        {"Needs fish", "Braucht Fischgrund"},
        {"Waiting for Mason", "Wartet auf Steinmetz"},
        {"Storage Full", "Lager voll"},
        {"Depleted", "Ersch\xC3\xB6pft"},
        {"No Deposit", "Kein Vorkommen"},
        {"No Water", "Kein Wasser"},
        {"No Research", "Forschung fehlt"},
        {"Suspended", "Ausgesetzt"},
        {"Sailing", "Auf See"},
        {"Whaling", "Walfang"},
        {"Returning", "R\xC3\xBC""ckkehr"},
        {"Waiting for hunter", "Wartet auf J\xC3\xA4ger"},
        {"Path blocked", "Weg blockiert"},
        {"No forest in range", "Kein Wald in Reichweite"},
        {"No nearby forest", "Kein Wald in Reichweite"},
        {"Game depleted", "Wild ersch\xC3\xB6pft"},
        {"Wildlife recovering", "Wild erholt sich"},
        {"Hunting", "Auf der Jagd"},
        {"Searching woods", "Sucht im Wald"},
        {"Searching", "Auf Suche"},
        {"At lodge", "An der H\xC3\xBCtte"},

        // --- Kontor Modal & HE Sidebar Details ---
        {"KONTOR  -  WAREHOUSE, LEDGER & SHIPYARD", "KONTOR  -  LAGER, BILANZ & WERFT"},
        {"Found a Kontor with your flagship first!",
         "Gründen Sie zuerst ein Kontor mit Ihrem Flaggschiff!"},
        {"Jump", "Zeigen"},
        {"Build Mat: ALLOWED", "Baumaterial: ERLAUBT"},
        {"Build Mat: DENIED", "Baumaterial: GESPERRT"},
        {"Prospect Ore", "Erz suchen"},
        {"+50t Storage (350g)", "+50t Lager (350g)"},
        {"SHIPYARD (Large Shipyard Ready):", "WERFT (Große Werft bereit):"},
        {"SHIPYARD (Small Shipyard - Large needed for Lg. ships):",
         "WERFT (Kleine Werft - Große für gr. Schiffe nötig):"},
        {"SHIPYARD (Build a Small or Large Shipyard first):",
         "WERFT (Zuerst Kleine oder Große Werft bauen):"},
        {"Recruit Scout (50g + 1 Tool)", "Kundschafter (50g + 1 Werkz.)"},
        {"Recruit Guard (250g)", "Wache ausheben (250g)"},
        {"Qty:", "Menge:"},
        {"Price:", "Preis:"},
        {"Up", "Hoch"},
        {"Dn", "Run."},
        {"GOOD         STOCK  ORDER          FREE TRADER",
         "WARE        BESTAND AUFTRAG        FREIER HÄNDLER"},
        {"Buy", "Kauf"},
        {"Buy full", "Voll"},
        {"Sell", "Verk."},
        {"Sell full", "Voll"},
        {"Clear", "Aus"},
        {"Close (K)", "Schließen (K)"},
        {"Anchored at sea", "Vor Anker"},
        {"Anchored off coast", "Vor K\xC3\xBCste verankert"},
        {"Outside Market Range", "Au\xC3\x9F""erhalb Marktbereich"},
        {"No Road at Entrance", "Keine Stra\xC3\x9F" "e am Eingang"},
        {"Route blocked", "Route blockiert"},
        {"Route paused", "Route pausiert"},
        {"Trade route active", "Handelsroute aktiv"},
        {"Click to edit trade", "Klick für Handel"},
        {"Unarmed (0 cannons max)", "Unbewaffnet (0 Kanonen)"},
        {"Select a ship class above", "Schiffsklasse oben wählen"},
        {"Hover any ship to view costs", "Schiff zeigen für Baukosten"},
        {"Dots=Ships | N=Polar S=Desert", "Punkte=Schiffe | N=Polar S=Wüste"},

        // --- Research, Diplomacy & Gameplay Toasts ---
        {"SCHOOL & UNIVERSITY  -  TECHNOLOGY RESEARCH TREE",
         "SCHULE & HOCHSCHULE  -  FORSCHUNGSBAUM"},
        {"DIPLOMACY  &  TREATIES", "DIPLOMATIE  &  VERTRÄGE"},
        {"No other factions discovered yet.", "Noch keine anderen Parteien entdeckt."},
        {"Weapons", "Waffen"},
        {"Military", "Militär"},
        {"Maritime", "Seefahrt"},
        {"Civilian", "Zivil"},
        {"Close (U)", "Schließen (U)"},
        {"Close (F11)", "Schließen (F11)"},
        {"Accept Peace", "Frieden annehmen"},
        {"Accept Ally", "Bündnis annehmen"},
        {"Accept Trade", "Handel annehmen"},
        {"Decline", "Ablehnen"},
        {"Sent..", "Gesendet"},
        {"Peace", "Frieden"},
        {"War", "Krieg"},
        {"Trade", "Handel"},
        {"Ally", "Bündnis"},
        {"No own ships available.", "Keine eigenen Schiffe vorhanden."},
        {"Ship construction started at Shipyard.", "Schiffsbau in der Werft gestartet."},
        {"Ship construction cancelled; resources refunded.",
         "Schiffsbau abgebrochen; Rohstoffe erstattet."},
        {"Unit dismissed.", "Einheit entlassen."},
        {"Units boarding nearby ship.", "Einheiten gehen an Bord."},
        {"No settlement yet — select your flagship to settle.",
         "Noch keine Siedlung — wählen Sie Ihr Flaggschiff zum Gründen."},
        {"Scout: click valid land to build Market House.",
         "Kundschafter: Freies Land für Markthaus wählen."},
        {"Click basket to cancel", "Korb klicken zum Abbrechen"},
        {"Commission staged ship", "Ausgewähltes Schiff bauen"},
        {"Ship construction in progress", "Schiffsbau läuft"},
        {"Cancel construction and refund resources", "Bau abbrechen und Rohstoffe erstatten"},
        {"Clear staged ship order", "Schiffsauswahl verwerfen"},
        // --- Messages (tr_message) and kinds of buildings ---
        {"Options",
         "Optionen"},
        {"Units landing/boarding — click or drag-box to select, right-click to move/prospect, [G] Board ship.",
         "Einheiten gehen an Land oder an Bord — antippen oder Rahmen ziehen zum Auswählen, Rechtsklick zum Bewegen/Erkunden, [G] an Bord."},
        {"Move unit closer to one of your ships (within 16 tiles) or right-click the ship to board.",
         "Einheit näher an ein eigenes Schiff bringen (höchstens 16 Felder) oder das Schiff rechtsklicken."},
        {"Sandbox Mode: 10,000,000 Gold & 5,000t of every resource!",
         "Sandbox-Modus: 10.000.000 Gold & 5.000t von jeder Ware!"},
        {"Sandbox grant is singleplayer only.",
         "Den Sandbox-Vorrat gibt es nur im Einzelspieler."},
        {"Quick Saved -> QuickSave.o153save",
         "Schnellgespeichert -> QuickSave.o153save"},
        {"Disconnected from multiplayer session",
         "Verbindung zum Mehrspieler-Spiel getrennt"},
        {"Multiplayer match started!",
         "Mehrspieler-Spiel gestartet!"},
        {"Toggled automated shuttle route for vessel.",
         "Automatische Pendelroute des Schiffs umgeschaltet."},
        {"Sail next to a Kontor to unload cargo holds.",
         "Zum Entladen neben ein Kontor segeln."},
        {"Scout & Pack Mule landing/boarding — click Scout to explore or prospect!",
         "Kundschafter & Packesel gehen an Land oder an Bord — Kundschafter zum Erkunden anklicken!"},
        {"Scout & Pack Mule selected — Right-click mountains to prospect ores, [M] Market House, [G] Board ship.",
         "Kundschafter & Packesel gewählt — Rechtsklick auf Berge sucht Erze, [M] Markthaus, [G] an Bord."},
        {"Units boarding ship.",
         "Einheiten gehen an Bord."},
        {"Moving to shore toward ship — right-click ship or press [G] when within 16 tiles to board.",
         "Einheiten gehen zum Ufer — ab 16 Feldern Abstand das Schiff rechtsklicken oder [G] drücken."},
        {"Joined match in progress (synced)!",
         "Laufendem Spiel beigetreten (synchronisiert)!"},
        {"Auto-resynced to host state!",
         "Automatisch mit dem Host abgeglichen!"},
        {"Creating the archipelago. One moment please...",
         "Die Inselwelt entsteht. Einen Moment bitte..."},
        {"Route refused: no reachable ocean dock at destination",
         "Route abgelehnt: am Ziel ist kein Hafen über das Meer erreichbar"},
        {"Order not sent: disconnected from multiplayer session",
         "Befehl nicht gesendet: keine Verbindung zum Mehrspieler-Spiel"},
        {"Order not sent: session is syncing snapshot",
         "Befehl nicht gesendet: das Spiel wird gerade abgeglichen"},
        {"Order not sent: command rejected at network admission",
         "Befehl nicht gesendet: vom Netzwerk abgelehnt"},
        {"Residence",
         "Wohnhaus"},
        {"Market / Kontor",
         "Markt / Kontor"},
        {"Market Booth",
         "Marktstand"},
        {"Public Service",
         "Öffentliches Gebäude"},
        {"Farm / Gathering",
         "Farm / Sammler"},
        {"Craft / Workshop",
         "Handwerk"},
        {"Mine / Quarry",
         "Mine / Steinbruch"},
        {"Harbor / Coastal",
         "Hafen / Küste"},
        {"Structure",
         "Bauwerk"},
    };
    return kMap;
}

/// The original's own names (Texte.dat) for a game installed in English; its fonts and the names
/// of a German installation are Windows-1252, see original_text().
const std::unordered_map<std::string_view, std::string_view>& german_original_table() {
    static const std::unordered_map<std::string_view, std::string_view> kMap = {
        {"Forest", "Wald"},
        {"Pioneer house", "Pionierhaus"},
        {"Settler's house", "Siedlerhaus"},
        {"Citizen's house", "Bürgerhaus"},
        {"Merchants", "Kaufmannshaus"},
        {"Ruin", "Ruine"},
        {"Aristocrats", "Aristokratenhaus"},
        {"Indigo field", "Indigofeld"},
        {"Hemp field", "Hanffeld"},
        {"Potato field", "Kartoffelfeld"},
        {"Grain field", "Getreidefeld"},
        {"Vineyard", "Weinberg"},
        {"Hops field", "Hopfenfeld"},
        {"Sugarcane", "Zuckerrohr"},
        {"Cotton field", "Baumwollfeld"},
        {"Spice field", "Gewürzfeld"},
        {"Tobacco field", "Tabakfeld"},
        {"Silk field", "Seidenfeld"},
        {"Medicinal herbs", "Heilkräuter"},
        {"Forester's hut", "Forsthaus"},
        {"Marble stonemason", "Marmorsteinmetz"},
        {"Stonemason", "Steinmetz"},
        {"Hunting lodge", "Jagdhütte"},
        {"Sheep farm", "Schaffarm"},
        {"Hemp plantation", "Hanfplantage"},
        {"Small farm", "Kleine Farm"},
        {"Fisherman's hut", "Fischerhütte"},
        {"Grain farm", "Getreidefarm"},
        {"Spice plantation", "Gewürzplantage"},
        {"Tobacco plantation", "Tabakplantage"},
        {"Sugar plantation", "Zuckerplantage"},
        {"Hops farm", "Hopfenfarm"},
        {"Silk plantation", "Seidenplantage"},
        {"Indigo plantation", "Indigoplantage"},
        {"Cotton plantation", "Baumwollplantage"},
        {"Cattle farm", "Rinderfarm"},
        {"Whaler", "Walfänger"},
        {"Winery", "Weingut"},
        {"Herb plantation", "Kräuterplantage"},
        {"Trapper", "Pelztierjäger"},
        {"Weaving mill", "Weberei"},
        {"Mill", "Mühle"},
        {"Bakery", "Bäckerei"},
        {"Weaver's hut", "Webstube"},
        {"Bow maker", "Bogenmacher"},
        {"Tobacco factory", "Tabakfabrik"},
        {"Dye works", "Färberei"},
        {"War machine builder", "Kriegsmaschinenbauer"},
        {"Gunsmith", "Büchsenmacher"},
        {"Distillery", "Brennerei"},
        {"Brewery", "Brauerei"},
        {"Ore smelter", "Erzschmelze"},
        {"Butcher's shop", "Metzgerei"},
        {"Smith", "Schmiede"},
        {"Small shipyard", "Kleine Werft"},
        {"Large shipyard", "Große Werft"},
        {"Salt works", "Saline"},
        {"Tannery", "Gerberei"},
        {"Tailor's shop", "Schneiderei"},
        {"Whale oil factory", "Transiederei"},
        {"Armorer", "Rüstungsschmied"},
        {"Ropemaker", "Seilerei"},
        {"Large ore smelter", "Große Erzschmelze"},
        {"Charcoal burner", "Köhlerei"},
        {"Large weapons smithy", "Große Waffenschmiede"},
        {"Small weapons smithy", "Kleine Waffenschmiede"},
        {"Cannon foundry", "Kanonengießerei"},
        {"Goldsmith", "Goldschmied"},
        {"Quarry", "Steinbruch"},
        {"Salt mine", "Salzmine"},
        {"Ore mine", "Erzmine"},
        {"Gold mine", "Goldmine"},
        {"Gem mine", "Edelsteinmine"},
        {"Large ore mine", "Große Erzmine"},
        {"Marble quarry", "Marmorsteinbruch"},
        {"Main market building", "Markthaus"},
        {"Warehouse", "Kontor"},
        {"Food and salt stand", "Marktstand für Nahrung und Salz"},
        {"Jewelry stand", "Marktstand für Schmuck"},
        {"Cloth and leather stand", "Marktstand für Stoffe und Leder"},
        {"Tobacco and spice stand", "Marktstand für Tabak und Gewürze"},
        {"Wine stand", "Marktstand für Wein"},
        {"Lamp oil stand", "Marktstand für Lampenöl"},
        {"Clothing stand", "Marktstand für Kleidung"},
        {"Chapel", "Kapelle"},
        {"Church", "Kirche"},
        {"Gallows", "Galgen"},
        {"Cathedral", "Kathedrale"},
        {"Tavern", "Wirtshaus"},
        {"Large tavern", "Großes Wirtshaus"},
        {"Doctor", "Arzt"},
        {"District Court", "Amtsgericht"},
        {"Well", "Brunnen"},
        {"School", "Schule"},
        {"Fire brigade", "Feuerwehr"},
        {"Theater", "Theater"},
        {"Public bath", "Badehaus"},
        {"Library", "Bibliothek"},
        {"University", "Hochschule"},
        {"Main Palace", "Palast"},
        {"Palace wing", "Palastflügel"},
        {"Palace corner", "Palastecke"},
        {"Palace archway", "Palastdurchgang"},
        {"Pavilion", "Pavillon"},
        {"Large fortress", "Große Festung"},
        {"Medium fortress", "Mittlere Festung"},
        {"Damaged warehouse", "Beschädigtes Kontor"},
        {"Damaged market building", "Beschädigtes Markthaus"},
        {"Small fortress", "Kleine Festung"},
        {"Defensive tower", "Wehrturm"},
        {"Cannon tower", "Kanonenturm"},
        {"Large city gate", "Großes Stadttor"},
        {"Small city gate", "Kleines Stadttor"},
        {"Large city gate open", "Großes Stadttor, offen"},
        {"Small city gate open", "Kleines Stadttor, offen"},
        {"Wall", "Mauer"},
        {"Watchtower", "Wachturm"},
        {"Wall access", "Maueraufgang"},
        {"Cobblestone street", "Pflasterstraße"},
        {"Stone pier", "Steinsteg"},
        {"Stone bridge", "Steinbrücke"},
        {"Grand bridge", "Prachtbrücke"},
        {"Dirt road", "Feldweg"},
        {"Wooden pier", "Holzsteg"},
        {"Wooden bridge", "Holzbrücke"},
        {"Marketplace", "Marktplatz"},
        {"Cobblestone square", "Gepflasterter Platz"},
        {"Monument", "Denkmal"},
        {"Obelisk", "Obelisk"},
        {"Ornamental well", "Zierbrunnen"},
        {"Ornamental hedge", "Zierhecke"},
        {"Ornamental entry", "Zierdurchgang"},
        {"Ornamental tree", "Zierbaum"},
        {"Flower bed", "Blumenbeet"},
        {"Ornamental square", "Zierplatz"},
        {"Ornamental fence", "Zierzaun"},
        {"River", "Fluss"},
        {"Surf", "Brandung"},
        {"Triumphal arch", "Triumphbogen"},
        {"Ocean", "Meer"},
        {"Palace, arch element", "Palast, Bogenelement"},
        {"Palace gate", "Palasttor"},
        {"Hall of Generals", "Feldherrnhalle"},
        {"Lions' portal", "Löwenportal"},
        {"Equestrian statue", "Reiterstandbild"},
        {"Fountain of Venus", "Venusbrunnen"},
        {"Ornamental garden", "Ziergarten"},
        {"Decorative flag", "Zierflagge"},
        {"Public buildings", "Öffentliche Gebäude"},
        {"Squares, Streets", "Plätze, Straßen"},
        {"Farms, Plantations", "Farmen, Plantagen"},
        {"Workshops", "Handwerksbetriebe"},
        {"Coastal buildings", "Küstengebäude"},
        {"Pits, Mines", "Gruben, Minen"},
        {"Military installations", "Militäranlagen"},
        {"Ornamentals", "Zierobjekte"},
        {"Continue game", "Spiel fortsetzen"},
        {"Pause!", "Pause!"},
    };
    return kMap;
}

std::uint8_t language_from_env() {
    const char* v = std::getenv("OPEN1503_LANG");
    return static_cast<std::uint8_t>(v != nullptr ? parse_language_code(v) : UiLanguage::English);
}

} // namespace

UiLanguage active_language() {
    return static_cast<UiLanguage>(g_active_lang.load(std::memory_order_relaxed));
}

void set_active_language(UiLanguage lang) {
    g_active_lang.store(static_cast<std::uint8_t>(lang), std::memory_order_relaxed);
}

UiLanguage parse_language_code(std::string_view code) {
    const std::string low = to_lower_ascii(code);
    if (low == "de" || low == "ger" || low == "deu" || low == "german" || low == "deutsch" ||
        low.rfind("de_", 0) == 0 || low.rfind("de-", 0) == 0) {
        return UiLanguage::German;
    }
    return UiLanguage::English;
}

UiLanguage detect_game_language(std::string_view gs_language,
                                const std::filesystem::path& texte_path) {
    if (parse_language_code(gs_language) == UiLanguage::German) {
        return UiLanguage::German;
    }
    if (!texte_path.empty()) {
        std::ifstream f(texte_path, std::ios::binary);
        if (f) {
            std::string buf(65536u, '\0');
            f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            buf.resize(static_cast<std::size_t>(f.gcount()));
            int de_hits = 0;
            int en_hits = 0;
            static constexpr std::string_view kDeMarkers[] = {
                "Marktplatz", "Kontor", "Beenden", "Einstellungen", "Speichern", "Pioniere"};
            static constexpr std::string_view kEnMarkers[] = {
                "Marketplace", "Warehouse", "Options", "Settings", "Save Game", "Pioneers"};
            for (const auto m : kDeMarkers) {
                if (buf.find(m) != std::string::npos) {
                    ++de_hits;
                }
            }
            for (const auto m : kEnMarkers) {
                if (buf.find(m) != std::string::npos) {
                    ++en_hits;
                }
            }
            if (de_hits >= 2 && de_hits > en_hits) {
                return UiLanguage::German;
            }
        }
    }
    return UiLanguage::English;
}

std::string_view tr(UiLanguage lang, std::string_view en) {
    if (lang == UiLanguage::English || en.empty()) {
        return en;
    }
    const auto& tbl = german_table();
    if (const auto it = tbl.find(en); it != tbl.end()) {
        return it->second;
    }
    return en;
}

std::string tr_message(std::string text) {
    if (!is_german()) {
        return text;
    }
    if (const std::string_view whole = tr(UiLanguage::German, text); whole != text) {
        return std::string(whole);
    }
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 12> kStarts = {{
        {"Start failed: ", "Start fehlgeschlagen: "},
        {"Load failed: ", "Laden fehlgeschlagen: "},
        {"Save failed: ", "Speichern fehlgeschlagen: "},
        {"Host failed: ", "Hosten fehlgeschlagen: "},
        {"Join failed: ", "Beitritt fehlgeschlagen: "},
        {"Cannot build: ", "Bau nicht möglich: "},
        {"Cannot place road: ", "Straße nicht möglich: "},
        {"MP start error: ", "Mehrspieler-Start fehlgeschlagen: "},
        {"Snapshot rejected: ", "Spielabgleich abgelehnt: "},
        {"Snapshot rejected (metadata): ", "Spielabgleich abgelehnt (Metadaten): "},
        {"Simulation fault: ", "Simulationsfehler: "},
        {"Cannot issue orders: ", "Keine Befehle möglich: "},
    }};
    for (const auto& [en, de] : kStarts) {
        if (text.starts_with(en)) {
            return std::string(de) + text.substr(en.size());
        }
    }
    return text;
}

std::string original_text(std::string_view english) {
    std::string key; // the file has a few doubled and trailing spaces
    for (const char c : english) {
        if (c != ' ' || (!key.empty() && key.back() != ' ')) {
            key.push_back(c);
        }
    }
    while (!key.empty() && key.back() == ' ') {
        key.pop_back();
    }
    const auto it = german_original_table().find(key);
    if (it == german_original_table().end()) {
        return std::string(english);
    }
    std::string out;
    const std::string_view de = it->second;
    for (std::size_t i = 0; i < de.size(); ++i) {
        const auto c = static_cast<unsigned char>(de[i]);
        if ((c == 0xC2 || c == 0xC3) && i + 1 < de.size()) {
            const auto next = static_cast<unsigned char>(de[++i]);
            out.push_back(static_cast<char>(c == 0xC3 ? next + 0x40 : next));
        } else {
            out.push_back(de[i]);
        }
    }
    return out;
}

} // namespace anno::ui
