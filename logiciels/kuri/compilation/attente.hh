/* SPDX-License-Identifier: GPL-2.0-or-later
 * The Original Code is Copyright (C) 2021 Kévin Dietrich. */

#pragma once

#include "arbre_syntaxique/prodeclaration.hh"

#include <cassert>
#include <variant>

struct Atome;
struct Attente;
struct EspaceDeTravail;
struct Fichier;
struct Message;
struct MétaProgramme;
struct OpérateurBinaire;
struct UnitéCompilation;

using Type = NoeudDéclarationType;

namespace kuri {
struct chaine;
}

enum class PhaseCompilation : int;

/** -----------------------------------------------------------------
 * \{ */

/* Représente la condition pour laquelle l'attente est bloquée. */
struct ConditionBlocageAttente {
    PhaseCompilation phase{};
};

/** \} */

/** -----------------------------------------------------------------
 * « Table virtuelle » pour les opérations sur les attentes.
 * \{ */

struct InfoTypeAttente {
    /* Rappel pour retourner l'unité de compilation de l'objet attendu. Peut retourner nul si
     * l'objet n'a pas d'unité de compilation (par exemple un symbole indéfini n'a pas d'unité). */
    UnitéCompilation *(*unité_pour_attente)(Attente const &attente);

    /* Rappel pour retourner la condition qui fait que l'attente est bloquée, que la compilation ne
     * peut continuer. */
    ConditionBlocageAttente (*condition_blocage)(Attente const &attente);

    /* Rappel pour retourner un commentaire décrivant ce sur quoi l'on attend. */
    kuri::chaine (*commentaire)(UnitéCompilation const *unité, Attente const &attente);

    /* Rappel pour retourner si l'attente est résolue, que la compilation de l'unité peut
     * reprendre. */
    bool (*est_résolue)(EspaceDeTravail *espace, UnitéCompilation const *unité, Attente &attente);

    /* Rappel pour émettre erreur selon l'attente. */
    void (*émets_erreur)(UnitéCompilation const *unité, Attente const &attente);
};

/** \} */

/** -----------------------------------------------------------------
 * \{ */

template <typename T>
struct AttenteSur {
    T valeur;
};

// Types spéciaux pour attendre le chargement ou le lexage d'un fichier. Cette attente n'est
// possible que pour les fichiers devant être chargés plusieurs fois pour différents espaces (le
// chargement et le lexage sont uniques).
struct FichierÀCharger {
    Fichier *fichier;
};

struct FichierÀLexer {
    Fichier *fichier;
};

struct FichierÀParser {
    Fichier *fichier;
};

struct OpérateurPour {
    Type const *type;
};

struct InitialisationType {
    Type const *type;
};

struct InfoDeType {
    Type const *type;
};

struct DonnéesAttenteNoeudCode {
    UnitéCompilation *unité = nullptr;
    NoeudExpression *noeud = nullptr;
};

struct DonnéesAttenteMessage {
    UnitéCompilation *unité = nullptr;
    Message *message = nullptr;
};

struct SymboleAttendu {
    NoeudExpression *expression = nullptr;
};

/* Comme AttenteSurDéclaration, mais seul le type (NoeudExpression.type) est attendu, pas les
 * rubriques ou autre chose. */
struct TypeDéclaration {
    NoeudDéclaration *déclaration = nullptr;
};

struct Info_Attente_Ajoute_Contexte {
    UnitéCompilation *unité = nullptr;
    NoeudExpressionRubrique const *rubrique = nullptr;
};

using AttenteSurType = AttenteSur<Type const *>;
using AttenteSurMétaProgramme = AttenteSur<MétaProgramme *>;
using AttenteSurDéclaration = AttenteSur<NoeudDéclaration *>;
using AttenteSurTypeDéclaration = AttenteSur<TypeDéclaration>;
using AttenteSurSymbole = AttenteSur<SymboleAttendu>;
using AttenteSurOpérateur = AttenteSur<NoeudExpression *>;
using AttenteSurMessage = AttenteSur<DonnéesAttenteMessage>;
using AttenteSurRI = AttenteSur<Atome **>;
using AttenteSurChargement = AttenteSur<FichierÀCharger>;
using AttenteSurLexage = AttenteSur<FichierÀLexer>;
using AttenteSurParsage = AttenteSur<FichierÀParser>;
using AttenteSurNoeudCode = AttenteSur<DonnéesAttenteNoeudCode>;
using AttenteSurOpérateurPour = AttenteSur<OpérateurPour>;
using AttenteSurInitialisationType = AttenteSur<InitialisationType>;
using AttenteSurInfoType = AttenteSur<InfoDeType>;
using AttenteSurSynthétisationOpérateur = AttenteSur<OpérateurBinaire const *>;
using AttenteSurAjouteContexte = AttenteSur<Info_Attente_Ajoute_Contexte>;

/** \} */

/** -----------------------------------------------------------------
 * Déclaration d'InfoTypeAttente pour chaque type d'attente.
 * \{ */

template <typename T>
struct SélecteurInfoTypeAttente;

#define DÉCLARE_INFO_TYPE_ATTENTE(__nom__, __type__)                                              \
    extern InfoTypeAttente info_type_attente_sur_##__nom__;                                       \
    template <>                                                                                   \
    struct SélecteurInfoTypeAttente<__type__> {                                                   \
        static constexpr InfoTypeAttente *type = &info_type_attente_sur_##__nom__;                \
    }

DÉCLARE_INFO_TYPE_ATTENTE(type, AttenteSurType);
DÉCLARE_INFO_TYPE_ATTENTE(déclaration, AttenteSurDéclaration);
DÉCLARE_INFO_TYPE_ATTENTE(type_déclaration, AttenteSurTypeDéclaration);
DÉCLARE_INFO_TYPE_ATTENTE(opérateur, AttenteSurOpérateur);
DÉCLARE_INFO_TYPE_ATTENTE(métaprogramme, AttenteSurMétaProgramme);
DÉCLARE_INFO_TYPE_ATTENTE(ri, AttenteSurRI);
DÉCLARE_INFO_TYPE_ATTENTE(symbole, AttenteSurSymbole);
DÉCLARE_INFO_TYPE_ATTENTE(message, AttenteSurMessage);
DÉCLARE_INFO_TYPE_ATTENTE(chargement, AttenteSurChargement);
DÉCLARE_INFO_TYPE_ATTENTE(lexage, AttenteSurLexage);
DÉCLARE_INFO_TYPE_ATTENTE(parsage, AttenteSurParsage);
DÉCLARE_INFO_TYPE_ATTENTE(noeud_code, AttenteSurNoeudCode);
DÉCLARE_INFO_TYPE_ATTENTE(opérateur_pour, AttenteSurOpérateurPour);
DÉCLARE_INFO_TYPE_ATTENTE(initialisation_type, AttenteSurInitialisationType);
DÉCLARE_INFO_TYPE_ATTENTE(info_type, AttenteSurInfoType);
DÉCLARE_INFO_TYPE_ATTENTE(synthétisation_opérateur, AttenteSurSynthétisationOpérateur);
DÉCLARE_INFO_TYPE_ATTENTE(ajoute_contexte, AttenteSurAjouteContexte);

#undef DÉCLARE_INFO_TYPE_ATTENTE

/** \} */

/** -----------------------------------------------------------------
 * \{ */

/* Représente une attente, c'est-à-dire ce dont une unité de compilation nécessite pour continuer
 * son chemin dans la compilation. */
struct Attente {
  protected:
    using TypeAttente = std::variant<std::monostate,
                                     AttenteSurType,
                                     AttenteSurMétaProgramme,
                                     AttenteSurDéclaration,
                                     AttenteSurTypeDéclaration,
                                     AttenteSurSymbole,
                                     AttenteSurOpérateur,
                                     AttenteSurMessage,
                                     AttenteSurRI,
                                     AttenteSurChargement,
                                     AttenteSurLexage,
                                     AttenteSurParsage,
                                     AttenteSurNoeudCode,
                                     AttenteSurOpérateurPour,
                                     AttenteSurInitialisationType,
                                     AttenteSurInfoType,
                                     AttenteSurSynthétisationOpérateur,
                                     AttenteSurAjouteContexte>;

    TypeAttente attente{};

  public:
    InfoTypeAttente *info = nullptr;

  protected:
    template <typename T>
    Attente(AttenteSur<T> attente_sur)
        : attente(attente_sur), info(SélecteurInfoTypeAttente<AttenteSur<T>>::type)
    {
    }

  public:
    /* Construction. */

    Attente() = default;

    static Attente sur_lexage(Fichier *fichier)
    {
        assert(fichier);
        return AttenteSurLexage{FichierÀLexer{fichier}};
    }

    static Attente sur_chargement(Fichier *fichier)
    {
        assert(fichier);
        return AttenteSurChargement{FichierÀCharger{fichier}};
    }

    static Attente sur_parsage(Fichier *fichier)
    {
        assert(fichier);
        return AttenteSurParsage{FichierÀParser{fichier}};
    }

    static Attente sur_type(Type const *type)
    {
        assert(type);
        return AttenteSurType{type};
    }

    static Attente sur_métaprogramme(MétaProgramme *métaprogramme)
    {
        assert(métaprogramme);
        return AttenteSurMétaProgramme{métaprogramme};
    }

    static Attente sur_déclaration(NoeudDéclaration *déclaration)
    {
        assert(déclaration);
        return AttenteSurDéclaration{déclaration};
    }

    static Attente sur_type_déclaration(NoeudDéclaration *déclaration)
    {
        assert(déclaration);
        return AttenteSurTypeDéclaration{déclaration};
    }

    static Attente sur_symbole(NoeudExpression *ident)
    {
        assert(ident);
        return AttenteSurSymbole{SymboleAttendu{ident}};
    }

    static Attente sur_opérateur(NoeudExpression *operateur)
    {
        assert(operateur);
        return AttenteSurOpérateur{operateur};
    }

    static Attente sur_message(UnitéCompilation *unité, Message *message)
    {
        assert(message);
        return AttenteSurMessage{DonnéesAttenteMessage{unité, message}};
    }

    static Attente sur_ri(Atome **atome)
    {
        assert(atome);
        return AttenteSurRI{atome};
    }

    static Attente sur_noeud_code(UnitéCompilation *unité, NoeudExpression *noeud)
    {
        assert(noeud);
        return AttenteSurNoeudCode{DonnéesAttenteNoeudCode{unité, noeud}};
    }

    static Attente sur_opérateur_pour(Type const *type)
    {
        assert(type);
        return AttenteSurOpérateurPour{OpérateurPour{type}};
    }

    static Attente sur_initialisation_type(Type const *type)
    {
        assert(type);
        return AttenteSurInitialisationType{InitialisationType{type}};
    }

    static Attente sur_info_type(Type const *type)
    {
        assert(type);
        return AttenteSurInfoType{type};
    }

    static Attente sur_synthétisation_opérateur(OpérateurBinaire const *opérateur_binaire)
    {
        assert(opérateur_binaire);
        return AttenteSurSynthétisationOpérateur{opérateur_binaire};
    }

    static Attente sur_ajoute_contexte(UnitéCompilation *unité,
                                       NoeudExpressionRubrique const *rubrique)
    {
        assert(rubrique);
        return AttenteSurAjouteContexte{Info_Attente_Ajoute_Contexte{unité, rubrique}};
    }

    /* Discrimination. */

    /* Retourne vrai si l'attente est valide, c'est-à-dire qu'elle contient quelque chose sur quoi
     * attendre. */
    bool est_valide() const
    {
        return attente.index() != std::variant_npos && attente.index() != 0;
    }

    template <typename T>
    bool est() const
    {
        return std::holds_alternative<T>(attente);
    }

    /* Accès. */

    Type const *type() const
    {
        assert(est<AttenteSurType>());
        return std::get<AttenteSurType>(attente).valeur;
    }

    MétaProgramme *métaprogramme() const
    {
        assert(est<AttenteSurMétaProgramme>());
        return std::get<AttenteSurMétaProgramme>(attente).valeur;
    }

    NoeudDéclaration *déclaration() const
    {
        assert(est<AttenteSurDéclaration>());
        return std::get<AttenteSurDéclaration>(attente).valeur;
    }

    NoeudDéclaration *type_déclaration() const
    {
        assert(est<AttenteSurTypeDéclaration>());
        return std::get<AttenteSurTypeDéclaration>(attente).valeur.déclaration;
    }

    NoeudExpression *symbole() const
    {
        assert(est<AttenteSurSymbole>());
        return std::get<AttenteSurSymbole>(attente).valeur.expression;
    }

    NoeudExpression *opérateur() const
    {
        assert(est<AttenteSurOpérateur>());
        return std::get<AttenteSurOpérateur>(attente).valeur;
    }

    DonnéesAttenteMessage message() const
    {
        assert(est<AttenteSurMessage>());
        return std::get<AttenteSurMessage>(attente).valeur;
    }

    Atome **ri() const
    {
        assert(est<AttenteSurRI>());
        return std::get<AttenteSurRI>(attente).valeur;
    }

    Fichier *fichier_à_charger() const
    {
        assert(est<AttenteSurChargement>());
        return std::get<AttenteSurChargement>(attente).valeur.fichier;
    }

    Fichier *fichier_à_lexer() const
    {
        assert(est<AttenteSurLexage>());
        return std::get<AttenteSurLexage>(attente).valeur.fichier;
    }

    Fichier *fichier_à_parser() const
    {
        assert(est<AttenteSurParsage>());
        return std::get<AttenteSurParsage>(attente).valeur.fichier;
    }

    DonnéesAttenteNoeudCode noeud_code() const
    {
        assert(est<AttenteSurNoeudCode>());
        return std::get<AttenteSurNoeudCode>(attente).valeur;
    }

    Type const *opérateur_pour() const
    {
        assert(est<AttenteSurOpérateurPour>());
        return std::get<AttenteSurOpérateurPour>(attente).valeur.type;
    }

    Type const *initialisation_type() const
    {
        assert(est<AttenteSurInitialisationType>());
        return std::get<AttenteSurInitialisationType>(attente).valeur.type;
    }

    Type const *info_type() const
    {
        assert(est<AttenteSurInfoType>());
        return std::get<AttenteSurInfoType>(attente).valeur.type;
    }

    OpérateurBinaire const *synthétisation_opérateur() const
    {
        assert(est<AttenteSurSynthétisationOpérateur>());
        return std::get<AttenteSurSynthétisationOpérateur>(attente).valeur;
    }

    Info_Attente_Ajoute_Contexte rubrique_ajoute_contexte() const
    {
        assert(est<AttenteSurAjouteContexte>());
        return std::get<AttenteSurAjouteContexte>(attente).valeur;
    }

    kuri::chaine donne_commentaire(UnitéCompilation const *unité) const;
};

/** \} */
