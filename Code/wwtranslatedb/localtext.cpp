#include "localtext.h"
#include "translatedb.h"

namespace
{

struct LocalTextEntry
{
	const unichar_t *	English;
	const unichar_t *	German;
	const unichar_t *	French;
};

//	Keep the translations about as long as the English text: they share its place in the dialogs.
const LocalTextEntry Entries[] =
{
	// Enhancements tab
	{ U_CHAR("Enhancements"),				U_CHAR("Verbesserungen"),				U_CHAR("Am\u00E9liorations") },
	{ U_CHAR("Upscaler *"),					U_CHAR("Upscaler *"),					U_CHAR("Upscaler *") },
	{ U_CHAR("Render scale *"),				U_CHAR("Render-Skalierung *"),			U_CHAR("\u00C9chelle de rendu *") },
	{ U_CHAR("Volumetric fog *"),			U_CHAR("Volumetr. Nebel *"),			U_CHAR("Brouillard vol. *") },
	{ U_CHAR("Draw distance"),				U_CHAR("Sichtweite"),					U_CHAR("Distance de vue") },
	{ U_CHAR("FOV (4:3)"),					U_CHAR("Sichtfeld (4:3)"),				U_CHAR("Vision (4:3)") },
	{ U_CHAR("HUD scale"),					U_CHAR("HUD-Gr\u00F6\u00DFe"),			U_CHAR("Taille HUD") },
	{ U_CHAR("Max FPS"),					U_CHAR("Max. FPS"),						U_CHAR("FPS max.") },
	{ U_CHAR("Ray tracing"),				U_CHAR("Raytracing"),					U_CHAR("Ray tracing") },
	{ U_CHAR("Lighting and effects"),		U_CHAR("Licht und Effekte"),			U_CHAR("\u00C9clairage et effets") },
	{ U_CHAR("Models and textures"),		U_CHAR("Modelle und Texturen"),			U_CHAR("Mod\u00E8les et textures") },
	{ U_CHAR("Camera and scene"),			U_CHAR("Kamera und Szene"),				U_CHAR("Cam\u00E9ra et sc\u00E8ne") },
	{ U_CHAR("Input"),						U_CHAR("Eingabe"),						U_CHAR("Commandes") },
	{ U_CHAR("RT sun shadows *"),			U_CHAR("RT-Sonnenschatten *"),			U_CHAR("Ombres du soleil RT *") },
	{ U_CHAR("RT ambient occlusion *"),		U_CHAR("RT-Kontaktschatten *"),		U_CHAR("Occlusion amb. RT *") },
	{ U_CHAR("RT reflections *"),			U_CHAR("RT-Spiegelungen *"),			U_CHAR("Reflets RT *") },
	{ U_CHAR("RT indirect light *"),		U_CHAR("RT-Indirektlicht *"),			U_CHAR("Lum. indirecte RT *") },
	{ U_CHAR("RT level lighting *"),		U_CHAR("RT-Levelbeleuchtung *"),		U_CHAR("\u00C9clairage RT *") },
	{ U_CHAR("RT water *"),					U_CHAR("RT-Wasser *"),					U_CHAR("Eau RT *") },
	{ U_CHAR("Weapon lights *"),			U_CHAR("Waffenlicht *"),				U_CHAR("Lueur des armes *") },
	{ U_CHAR("Glowing surfaces *"),			U_CHAR("Leuchtende Fl\u00E4chen *"),	U_CHAR("Surfaces lumineuses *") },
	{ U_CHAR("HDR and bloom *"),			U_CHAR("HDR und Bloom *"),				U_CHAR("HDR et bloom *") },
	{ U_CHAR("Volumetric smoke *"),			U_CHAR("Volumetr. Rauch *"),			U_CHAR("Fum\u00E9e volum\u00E9trique *") },
	{ U_CHAR("Soft, lit particles *"),		U_CHAR("Weiche Partikel *"),			U_CHAR("Particules douces *") },
	{ U_CHAR("HD textures *"),				U_CHAR("HD-Texturen *"),				U_CHAR("Textures HD *") },
	{ U_CHAR("Bump maps *"),				U_CHAR("Bump-Maps *"),					U_CHAR("Bump mapping *") },
	{ U_CHAR("Smooth silhouettes *"),		U_CHAR("Glatte Konturen *"),			U_CHAR("Contours liss\u00E9s *") },
	{ U_CHAR("Lit decals *"),				U_CHAR("Beleuchtete Decals *"),			U_CHAR("Impacts \u00E9clair\u00E9s *") },
	{ U_CHAR("Grass *"),					U_CHAR("Gras *"),						U_CHAR("Herbe *") },
	{ U_CHAR("Motion blur"),				U_CHAR("Bewegungsunsch\u00E4rfe"),		U_CHAR("Flou de mouvement") },
	{ U_CHAR("Depth of field"),				U_CHAR("Tiefensch\u00E4rfe"),			U_CHAR("Profondeur de champ") },
	{ U_CHAR("Max detail LOD"),				U_CHAR("Maximale Details"),				U_CHAR("D\u00E9tails maximum") },
	{ U_CHAR("Explosion debris"),			U_CHAR("Explosionstr\u00FCmmer"),		U_CHAR("D\u00E9bris d'explosion") },
	{ U_CHAR("Headphone 3D audio"),			U_CHAR("3D-Ton f\u00FCr Kopfh\u00F6rer"),	U_CHAR("Audio 3D au casque") },
	{ U_CHAR("Room reverb"),				U_CHAR("Raumhall"),						U_CHAR("R\u00E9verb\u00E9ration") },
	{ U_CHAR("Raw mouse input *"),			U_CHAR("Direkte Mauseingabe *"),		U_CHAR("Souris directe *") },
	{ U_CHAR("Off (bilinear)"),				U_CHAR("Aus (bilinear)"),				U_CHAR("Non (bilin\u00E9aire)") },
	{ U_CHAR("TAAU (built-in)"),			U_CHAR("TAAU (eingebaut)"),				U_CHAR("TAAU (int\u00E9gr\u00E9)") },
	{ U_CHAR("100% (native)"),				U_CHAR("100% (nativ)"),					U_CHAR("100 % (natif)") },
	{ U_CHAR("67% (Quality)"),				U_CHAR("67% (Qualit\u00E4t)"),			U_CHAR("67 % (Qualit\u00E9)") },
	{ U_CHAR("58% (Balanced)"),				U_CHAR("58% (Ausgewogen)"),				U_CHAR("58 % (\u00C9quilibr\u00E9)") },
	{ U_CHAR("50% (Performance)"),			U_CHAR("50% (Leistung)"),				U_CHAR("50 % (Performance)") },
	{ U_CHAR("33% (Ultra perf.)"),			U_CHAR("33% (Ultra-Leistung)"),			U_CHAR("33 % (Ultra perf.)") },
	{ U_CHAR("Original"),					U_CHAR("Original"),						U_CHAR("D'origine") },
	{ U_CHAR("Off"),						U_CHAR("Aus"),							U_CHAR("Non") },
	{ U_CHAR("Low"),						U_CHAR("Niedrig"),						U_CHAR("Faible") },
	{ U_CHAR("Medium"),						U_CHAR("Mittel"),						U_CHAR("Moyen") },
	{ U_CHAR("High"),						U_CHAR("Hoch"),							U_CHAR("\u00C9lev\u00E9") },

	// Video tab
	{ U_CHAR("Display Mode:"),				U_CHAR("Anzeigemodus:"),				U_CHAR("Mode d'affichage :") },
	{ U_CHAR("Fullscreen"),					U_CHAR("Vollbild"),						U_CHAR("Plein \u00E9cran") },
	{ U_CHAR("Borderless window"),			U_CHAR("Randloses Fenster"),			U_CHAR("Fen\u00EAtre sans bordure") },
	{ U_CHAR("Windowed"),					U_CHAR("Fenster"),						U_CHAR("Fen\u00EAtre") },
	{ U_CHAR("  - native"),					U_CHAR("  - nativ"),					U_CHAR("  - native") },
	{ U_CHAR("Lock mouse to window in menus"), U_CHAR("Maus in Men\u00FCs im Fenster halten"), U_CHAR("Garder la souris dans la fen\u00EAtre") },
	{ U_CHAR("Language:"),					U_CHAR("Sprache:"),						U_CHAR("Langue :") },
	{ U_CHAR("Press Back to apply the new resolution or display mode."),
		U_CHAR("Mit 'Zur\u00FCck' werden Aufl\u00F6sung und Anzeigemodus \u00FCbernommen."),
		U_CHAR("Cliquez sur Retour pour appliquer la r\u00E9solution ou le mode d'affichage.") },
	{ U_CHAR("Press Back to change the language."),
		U_CHAR("Mit 'Zur\u00FCck' wird die Sprache umgestellt."),
		U_CHAR("Cliquez sur Retour pour changer de langue.") },
	//	(without accents: shown in a message box)
	{ U_CHAR("The graphics driver was reset. Please start the game again."),
		U_CHAR("Der Grafiktreiber wurde neu gestartet. Bitte starten Sie das Spiel neu."),
		U_CHAR("Le pilote graphique s'est interrompu. Relancez le jeu.") },
	{ U_CHAR("Press Back to apply the changes."),
		U_CHAR("Mit 'Zur\u00FCck' werden die \u00C4nderungen \u00FCbernommen."),
		U_CHAR("Cliquez sur Retour pour appliquer les changements.") },
	{ U_CHAR("Keep this resolution?"),
		U_CHAR("Diese Aufl\u00F6sung behalten?"),
		U_CHAR("Conserver cette r\u00E9solution ?") },
	{ U_CHAR("If you don't answer, the previous one returns in %d seconds."),
		U_CHAR("Ohne Antwort kehrt in %d Sekunden die vorherige zur\u00FCck."),
		U_CHAR("Sans r\u00E9ponse, la pr\u00E9c\u00E9dente revient dans %d secondes.") },

	// Performance tab and the note about a restart
	{ U_CHAR("Lightmaps"),					U_CHAR("Lightmaps"),					U_CHAR("Lightmaps") },
	{ U_CHAR("* Takes effect after restarting the game."),
		U_CHAR("* Wirkt erst nach einem Neustart des Spiels."),
		U_CHAR("* Prend effet apr\u00E8s le red\u00E9marrage du jeu.") },
	{ U_CHAR("Restart needed"),				U_CHAR("Neustart erforderlich"),		U_CHAR("Red\u00E9marrage n\u00E9cessaire") },
	{ U_CHAR("Some changes take effect after restarting the game."),
		U_CHAR("Einige \u00C4nderungen werden erst nach einem Neustart des Spiels wirksam."),
		U_CHAR("Certains changements ne prendront effet qu'apr\u00E8s le red\u00E9marrage du jeu.") },

	// Elsewhere
	{ U_CHAR("Kills"),						U_CHAR("Kills"),						U_CHAR("Tu\u00E9s") },
	{ U_CHAR("Deaths"),						U_CHAR("Tode"),							U_CHAR("Morts") },
	{ U_CHAR("Mod Package:"),				U_CHAR("Mod-Paket:"),					U_CHAR("Pack de mods :") },
	{ U_CHAR("Exit"),						U_CHAR("Beenden"),						U_CHAR("Quitter") },
};

bool Same (const unichar_t *a, const unichar_t *b)
{
	while (*a != 0 && *a == *b) {
		++a;
		++b;
	}
	return *a == *b;
}

}	// namespace


const unichar_t *
Local_Text (const unichar_t *english)
{
	const uint32 language = TranslateDBClass::Get_Current_Language ();
	if (english == nullptr || (language != TranslateDBClass::LANGID_GERMAN && language != TranslateDBClass::LANGID_FRENCH)) {
		return english;
	}
	for (const LocalTextEntry &entry : Entries) {
		if (Same (entry.English, english)) {
			return language == TranslateDBClass::LANGID_GERMAN ? entry.German : entry.French;
		}
	}
	return english;
}


const unichar_t *
Short_Text (const unichar_t *text, const unichar_t *english, size_t max_length)
{
	return ::u_strlen (text) <= max_length ? text : Local_Text (english);
}
