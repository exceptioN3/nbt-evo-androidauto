/* Multi-language UI strings for NBT EVO Android Auto (EN, ES, DE, FR, IT, NL, PT).
 * Ported from bmw-cic-mmi/aa/src/plugin/aap_i18n.h. UTF-8 without BOM. */
#ifndef EVO_AA_I18N_H
#define EVO_AA_I18N_H

enum EvoLang {
    EVO_EN = 0, EVO_ES, EVO_DE, EVO_FR, EVO_IT, EVO_NL, EVO_PT, EVO_LANGS
};

static int evo_lang_from_bmw(int e) {
    switch (e) {
    case 1:  return EVO_DE;
    case 4:  return EVO_ES;
    case 5:  return EVO_IT;
    case 6:  return EVO_FR;
    case 7:  return EVO_NL;
    case 17: return EVO_PT;
    default: return EVO_EN;
    }
}

static int evo_streq(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

struct EvoTextRow { const char* t[EVO_LANGS]; };

static const EvoTextRow kEvoTexts[] = {
    {{"Idle - Press Connect", "Inactivo - Pulsa Conectar", "Bereit - Verbinden druecken",
      "Inactif - Appuyer Connecter", "Pronto - Premi Connetti", "Gereed - Druk Verbinden",
      "Pronto - Prima Ligar"}},
    {{"Waiting for phone...", "Esperando movil...", "Warte auf Telefon...",
      "Attente du telephone...", "In attesa del telefono...", "Wachten op telefoon...",
      "A aguardar telemovel..."}},
    {{"AA: session active", "AA: sesion activa", "AA: Sitzung aktiv",
      "AA : session active", "AA: sessione attiva", "AA: sessie actief",
      "AA: sessao ativa"}},
    {{"AA: AOA accessory detected", "AA: accesorio AOA detectado", "AA: AOA-Geraet erkannt",
      "AA : accessoire AOA detecte", "AA: accessorio AOA rilevato", "AA: AOA-accessoire gevonden",
      "AA: acessorio AOA detetado"}},
    {{"AA: phone detected, switching to AOA", "AA: movil detectado, cambiando a AOA", "AA: Telefon erkannt, wechsle zu AOA",
      "AA : telephone detecte, passage en AOA", "AA: telefono rilevato, passaggio ad AOA",
      "AA: telefoon gevonden, overschakelen naar AOA", "AA: telemovel detetado, a mudar para AOA"}},
    {{"AA certificate missing", "Falta certificado AA", "AA-Zertifikat fehlt",
      "Certificat AA manquant", "Certificato AA mancante", "AA-certificaat ontbreekt",
      "Falta certificado AA"}},
    {{"No phone", "Sin movil", "Kein Telefon", "Pas de telephone", "Nessun telefono",
      "Geen telefoon", "Sem telemovel"}},
    {{"Session ended", "Sesion terminada", "Sitzung beendet", "Session terminee",
      "Sessione terminata", "Sessie beeindigd", "Sessao terminada"}},
    {{"Session ended with error", "Sesion terminada con error", "Sitzung mit Fehler beendet",
      "Session terminee avec erreur", "Sessione terminata con errore", "Sessie beeindigd met fout",
      "Sessao terminada com erro"}},
    {{"Stopped", "Detenido", "Gestoppt", "Arrete", "Fermato", "Gestopt", "Parado"}},
    {{"Daemon binary missing", "Falta binario nbtevo_aa", "nbtevo_aa fehlt",
      "Binaire nbtevo_aa manquant", "Binario nbtevo_aa mancante", "nbtevo_aa ontbreekt",
      "Binario nbtevo_aa em falta"}},
    {{"Failed to start daemon", "Error al iniciar daemon", "Daemon-Start fehlgeschlagen",
      "Echec demarrage daemon", "Errore avvio daemon", "Starten daemon mislukt",
      "Falha ao iniciar daemon"}},
    {{"Disconnecting...", "Desconectando...", "Trenne Verbindung...",
      "Deconnexion...", "Disconnessione...", "Verbreken...", "A desligar..."}}
};

static const char* evo_tr(int lang, const char* en) {
    if (!en || lang <= EVO_EN || lang >= EVO_LANGS) return en;
    for (unsigned i = 0; i < sizeof kEvoTexts / sizeof kEvoTexts[0]; ++i) {
        if (evo_streq(kEvoTexts[i].t[EVO_EN], en)) return kEvoTexts[i].t[lang];
    }
    return en;
}

#endif /* EVO_AA_I18N_H */
