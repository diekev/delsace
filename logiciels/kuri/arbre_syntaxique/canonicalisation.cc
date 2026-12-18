/* SPDX-License-Identifier: GPL-2.0-or-later
 * The Original Code is Copyright (C) 2023 Kévin Dietrich. */

#include "canonicalisation.hh"

#include "compilation/compilatrice.hh"
#include "compilation/contexte.hh"
#include "compilation/espace_de_travail.hh"
#include "compilation/typage.hh"
#include "utilitaires/log.hh"

#include "parsage/outils_lexemes.hh"

#include "assembleuse.hh"
#include "cas_genre_noeud.hh"
#include "noeud_expression.hh"
#include "utilitaires.hh"

/* ------------------------------------------------------------------------- */
/** \name Utilitaires locaux.
 * \{ */

/* Noeud global pour les expressions de non-initialisation, utilisé afin d'économiser un peu de
 * mémoire. */
static NoeudExpressionNonIntialisation non_initialisation{};

static NoeudExpression *crée_référence_pour_rubrique_employé(AssembleuseArbre *assem,
                                                             Lexème const *lexème,
                                                             NoeudExpression *expression_accédée,
                                                             TypeComposé *type_composé,
                                                             RubriqueTypeComposé const &rubrique);

/** \} */

/* ------------------------------------------------------------------------- */
/** \name Canonicalisation.
 * \{ */

Simplificatrice::Simplificatrice(Contexte *contexte)
    : m_contexte(contexte), espace(contexte->espace), assem(contexte->assembleuse),
      typeuse(contexte->espace->typeuse)
{
    m_expressions_blocs.empile_tableau();
}

NoeudExpression *Simplificatrice::simplifie(NoeudExpression *noeud)
{
    if (!noeud) {
        return nullptr;
    }

    switch (noeud->genre) {
        case GenreNoeud::COMMENTAIRE:
        case GenreNoeud::DÉCLARATION_BIBLIOTHÈQUE:
        case GenreNoeud::DIRECTIVE_DÉPENDANCE_BIBLIOTHÈQUE:
        case GenreNoeud::DÉCLARATION_MODULE:
        case GenreNoeud::EXPRESSION_PAIRE_DISCRIMINATION:
        case GenreNoeud::DÉCLARATION_CONSTANTE:
        case GenreNoeud::DIRECTIVE_FONCTION:
        case GenreNoeud::DIRECTIVE_AJOUTE_CONTEXTE:
        {
            break;
        }
        case GenreNoeud::DIRECTIVE_AJOUTE_FINI:
        {
            auto ajoute_fini = noeud->comme_ajoute_fini();
            simplifie(ajoute_fini->expression);
            break;
        }
        case GenreNoeud::DIRECTIVE_AJOUTE_INIT:
        {
            auto ajoute_init = noeud->comme_ajoute_init();
            simplifie(ajoute_init->expression);
            break;
        }
        case GenreNoeud::DÉCLARATION_ENTÊTE_FONCTION:
        {
            auto entête = noeud->comme_entête_fonction();

            if (entête->possède_drapeau(DrapeauxNoeudFonction::EST_EXTERNE)) {
                return entête;
            }

            fonction_courante = entête;
            simplifie(entête->corps);
            return entête;
        }
        case GenreNoeud::DÉCLARATION_OPÉRATEUR_POUR:
        {
            auto opérateur_pour = noeud->comme_opérateur_pour();
            fonction_courante = opérateur_pour;
            simplifie(opérateur_pour->corps);
            return opérateur_pour;
        }
        case GenreNoeud::DÉCLARATION_CORPS_FONCTION:
        {
            auto corps = noeud->comme_corps_fonction();

            if (corps->entête->possède_drapeau(DrapeauxNoeudFonction::EST_MACRO)) {
                return corps;
            }

            auto fut_dans_fonction = m_dans_fonction;
            m_dans_fonction = true;
            simplifie(corps->bloc);
            m_dans_fonction = fut_dans_fonction;

            if (corps->aide_génération_code == REQUIERS_CODE_EXTRA_RETOUR) {
                auto retourne = assem->crée_retourne(corps->lexème, nullptr);
                retourne->bloc_parent = corps->bloc;
                corps->bloc->ajoute_expression(retourne);
            }
            else if (corps->aide_génération_code == REQUIERS_RETOUR_UNION_VIA_RIEN) {
                crée_retourne_union_via_rien(corps->entête, corps->bloc, corps->lexème);
            }

            return corps;
        }
        case GenreNoeud::INSTRUCTION_COMPOSÉE:
        {
            auto bloc = noeud->comme_bloc();

            assem->bloc_courant(bloc);
            m_expressions_blocs.empile_tableau();

            POUR (*bloc->expressions.verrou_écriture()) {
                if (it->est_entête_fonction()) {
                    continue;
                }
                auto expression = simplifie(it);
                if (expression) {
                    if (it->est_appel() && expression->est_entête_fonction() &&
                        expression->comme_entête_fonction()->possède_drapeau(
                            DrapeauxNoeudFonction::EST_MACRO)) {
                        /* Nous substituons un appel par son macro, n'ajoutons pas le macro. */
                        continue;
                    }
                    ajoute_expression(expression);
                }
                /* Certaines expressions n'ont pas de substitution (par exemple les expressions
                 * finales des blocs des expressions-si). Nous devons les préserver. */
                else if (!it->est_emploie_contexte() && !it->est_tente()) {
                    ajoute_expression(it);
                }
            }

            auto nouvelles_expressions = m_expressions_blocs.donne_tableau_courant();
            bloc->expressions->remplace_données_par(nouvelles_expressions);

            m_expressions_blocs.dépile_tableau();
            assem->dépile_bloc();

            return bloc;
        }
        case GenreNoeud::OPÉRATEUR_BINAIRE:
        {
            auto expr_bin = noeud->comme_expression_binaire();

            if (expr_bin->type->est_type_type_de_données()) {
                noeud->substitution = assem->crée_référence_type(expr_bin->lexème, expr_bin->type);
                return noeud->substitution;
            }

            simplifie(expr_bin->opérande_gauche);
            simplifie(expr_bin->opérande_droite);

            if (expr_bin->op && expr_bin->op->est_arithmétique_pointeur) {
                return simplifie_arithmétique_pointeur(expr_bin);
            }

            if (expr_bin->possède_drapeau(DrapeauxNoeud::EST_ASSIGNATION_COMPOSEE)) {
                noeud->substitution = assem->crée_assignation_variable(
                    expr_bin->lexème,
                    expr_bin->opérande_gauche,
                    simplifie_opérateur_binaire(expr_bin, true));
                return noeud->substitution;
            }

            noeud->substitution = simplifie_opérateur_binaire(expr_bin, false);
            return noeud->substitution;
        }
        case GenreNoeud::EXPRESSION_LOGIQUE:
        {
            auto logique = noeud->comme_expression_logique();
            return simplifie_expression_logique(logique);
        }
        case GenreNoeud::EXPRESSION_ASSIGNATION_LOGIQUE:
        {
            auto logique = noeud->comme_assignation_logique();
            return simplifie_assignation_logique(logique);
        }
        case GenreNoeud::OPÉRATEUR_UNAIRE:
        {
            auto expr_un = noeud->comme_expression_unaire();

            if (expr_un->op && expr_un->op->genre == OpérateurUnaire::Genre::Négation) {
                if (expr_un->opérande->est_littérale_entier()) {
                    auto littérale = expr_un->opérande->comme_littérale_entier();
                    auto valeur_entière = int64_t(littérale->valeur);
                    valeur_entière = -valeur_entière;
                    littérale->valeur = uint64_t(valeur_entière);
                    expr_un->substitution = littérale;
                    return littérale;
                }
                if (expr_un->opérande->est_littérale_réel()) {
                    auto littérale = expr_un->opérande->comme_littérale_réel();
                    littérale->valeur = -littérale->valeur;
                    expr_un->substitution = littérale;
                    return littérale;
                }
            }

            simplifie(expr_un->opérande);

            /* op peut être nul pour les opérateurs ! et * */
            if (expr_un->op && !expr_un->op->est_basique) {
                auto appel = assem->crée_appel(
                    expr_un->lexème, expr_un->op->déclaration, expr_un->op->type_résultat);
                appel->paramètres_résolus.ajoute(expr_un->opérande);
                expr_un->substitution = appel;
                return appel;
            }

            return expr_un;
        }
        case GenreNoeud::EXPRESSION_PRISE_ADRESSE:
        {
            auto prise_adresse = noeud->comme_prise_adresse();
            if (prise_adresse->type->est_type_type_de_données()) {
                prise_adresse->substitution = assem->crée_référence_type(prise_adresse->lexème,
                                                                         prise_adresse->type);
                return prise_adresse->substitution;
            }
            simplifie(prise_adresse->opérande);
            return prise_adresse;
        }
        case GenreNoeud::EXPRESSION_NÉGATION_LOGIQUE:
        {
            auto négation = noeud->comme_négation_logique();
            simplifie(négation->opérande);
            return noeud;
        }
        case GenreNoeud::EXPRESSION_TYPE_DE:
        {
            /* change simplement le genre du noeud car le type de l'expression est le type de sa
             * sous expression */
            noeud->genre = GenreNoeud::EXPRESSION_RÉFÉRENCE_TYPE;
            noeud->aide_génération_code = EXPRESSION_TYPE_VIENT_DE_TYPE_DE;
            return noeud;
        }
        case GenreNoeud::DIRECTIVE_CUISINE:
        {
            auto cuisine = noeud->comme_cuisine();
            auto expr = cuisine->expression->comme_appel();
            cuisine->substitution = assem->crée_référence_déclaration(
                expr->lexème, expr->expression->comme_entête_fonction());
            return cuisine->substitution;
        }
        case GenreNoeud::INSTRUCTION_SI_STATIQUE:
        {
            auto inst = noeud->comme_si_statique();

            if (inst->condition_est_vraie) {
                simplifie(inst->bloc_si_vrai);
                inst->substitution = inst->bloc_si_vrai;
                return inst->substitution;
            }

            simplifie(inst->bloc_si_faux);
            inst->substitution = inst->bloc_si_faux;
            return inst->substitution;
        }
        case GenreNoeud::INSTRUCTION_SAUFSI_STATIQUE:
        {
            auto inst = noeud->comme_saufsi_statique();

            if (!inst->condition_est_vraie) {
                simplifie(inst->bloc_si_vrai);
                inst->substitution = inst->bloc_si_vrai;
                return inst->substitution;
            }

            simplifie(inst->bloc_si_faux);
            inst->substitution = inst->bloc_si_faux;
            return inst->substitution;
        }
        case GenreNoeud::EXPRESSION_RÉFÉRENCE_DÉCLARATION:
        {
            auto référence = noeud->comme_référence_déclaration();
            auto déclaration = référence->déclaration_référée;

            if (déclaration->est_déclaration_constante()) {
                auto decl_const = déclaration->comme_déclaration_constante();

                if (déclaration->type->est_type_type_de_données()) {
                    référence->substitution = assem->crée_référence_type(
                        référence->lexème, typeuse.type_type_de_données(déclaration->type));
                    return référence->substitution;
                }

                auto type = donne_type_primitif(déclaration->type);

                if (type->est_type_réel()) {
                    référence->substitution = assem->crée_littérale_réel(
                        référence->lexème,
                        déclaration->type,
                        decl_const->valeur_expression.réelle());
                    return référence->substitution;
                }

                if (type->est_type_bool()) {
                    référence->substitution = assem->crée_littérale_bool(
                        référence->lexème,
                        déclaration->type,
                        decl_const->valeur_expression.booléenne());
                    return référence->substitution;
                }

                if (est_type_entier(type)) {
                    référence->substitution = assem->crée_littérale_entier(
                        référence->lexème,
                        déclaration->type,
                        static_cast<uint64_t>(decl_const->valeur_expression.entière()));
                    return référence->substitution;
                }

                if (type->est_type_pointeur()) {
                    référence->substitution = assem->crée_littérale_entier(
                        référence->lexème,
                        déclaration->type,
                        static_cast<uint64_t>(decl_const->valeur_expression.entière()));
                    return référence->substitution;
                }

                /* À FAIRE : test que les opaques fonctionnent ici. */
                if (type->est_type_chaine()) {
                    référence->substitution = decl_const->expression;
                    return référence->substitution;
                }

                if (type->est_type_tableau_fixe()) {
                    référence->substitution = decl_const->expression;
                    return référence->substitution;
                }

                if (decl_const->valeur_expression.est_fonction()) {
                    référence->substitution = assem->crée_référence_déclaration(
                        référence->lexème, decl_const->valeur_expression.fonction());
                    return référence->substitution;
                }

                assert(false);
                return référence;
            }

            if (déclaration->est_déclaration_type()) {
                /* Crée un type de données au cas où la déclaration ne fut pas encore validée... */
                référence->substitution = assem->crée_référence_type(
                    référence->lexème,
                    typeuse.type_type_de_données(déclaration->comme_déclaration_type()));
                return référence->substitution;
            }

            if (déclaration->est_déclaration_variable()) {
                auto déclaration_variable = déclaration->comme_déclaration_variable();
                if (déclaration_variable->déclaration_vient_d_un_emploi) {
                    /* Transforme en un accès de rubrique. */
                    auto ref_decl_var = assem->crée_référence_déclaration(
                        référence->lexème, déclaration_variable->déclaration_vient_d_un_emploi);

                    auto type = ref_decl_var->type;
                    while (type->est_type_pointeur()) {
                        type = type_déréférencé_pour(type);
                    }

                    auto type_composé = type->comme_type_composé();
                    auto rubrique =
                        type_composé->rubriques[déclaration_variable->indice_rubrique_employée];

                    if (rubrique.possède_drapeau(RubriqueTypeComposé::PROVIENT_D_UN_EMPOI)) {
                        auto accès_rubrique = crée_référence_pour_rubrique_employé(
                            assem, référence->lexème, ref_decl_var, type_composé, rubrique);
                        référence->substitution = accès_rubrique;
                    }
                    else {
                        auto accès_rubrique = assem->crée_référence_rubrique(
                            référence->lexème,
                            ref_decl_var,
                            référence->type,
                            déclaration_variable->indice_rubrique_employée);
                        référence->substitution = accès_rubrique;
                    }
                }
            }

            if (!m_substitutions_boucles_pour.est_vide()) {
                /* Si nous somme dans le corps d'une boucle-pour personnalisée, substitue le
                 * paramètre de l'opérateur par la variable. */
                auto &données_substitution = m_substitutions_boucles_pour.haut();
                if (référence->déclaration_référée == données_substitution.param) {
                    référence->substitution = données_substitution.référence_paramètre;
                }
            }

            return noeud;
        }
        case GenreNoeud::EXPRESSION_RÉFÉRENCE_RUBRIQUE:
        {
            return simplifie_référence_rubrique(noeud->comme_référence_rubrique());
        }
        case GenreNoeud::EXPRESSION_RÉFÉRENCE_CONDITIONNELLE:
        {
            auto référence = noeud->comme_référence_conditionnelle();
            return simplifie_référence_conditionnelle(référence);
        }
        case GenreNoeud::EXPRESSION_RÉFÉRENCE_RUBRIQUE_UNION:
        {
            auto ref_rubrique_union = noeud->comme_référence_rubrique_union();
            simplifie(ref_rubrique_union->accédée);
            return ref_rubrique_union;
        }
        case GenreNoeud::EXPRESSION_COMME:
        {
            auto inst = noeud->comme_comme();
            auto expr = inst->expression;

            if (expr->type == inst->type) {
                simplifie(expr);
                noeud->substitution = expr;
                return expr;
            }

            if (expr->type->est_type_entier_constant() &&
                inst->transformation.type == TypeTransformation::ENTIER_VERS_POINTEUR) {
                expr->type = typeuse.type_entier_vers_pointeur;
                return inst;
            }

            simplifie(inst->expression);

            if (inst->transformation.type == TypeTransformation::EXTRAIT_EINI) {
                // À FAIRE : utilise une temporaire pour éviter d'évaluer 2 fois l'expression.
                auto lexème = inst->lexème;

                auto type_info_type = typeuse.type_info_type_;
                auto type_pointeur_info_type = typeuse.type_pointeur_pour(type_info_type, false);
                auto référence_rubrique = assem->crée_référence_rubrique(
                    lexème, inst->expression, type_pointeur_info_type, 1);

                auto expression_pour_info_de = assem->crée_référence_type(lexème);
                expression_pour_info_de->type = typeuse.type_type_de_données(inst->type);
                auto expr_info_de = assem->crée_info_de(lexème, expression_pour_info_de);
                expr_info_de->type = type_pointeur_info_type;

                auto expression_pour_type_pointer_info_type = assem->crée_expression_unaire(
                    lexème, assem->crée_référence_déclaration(lexème));

                auto transtype_info_de = assem->crée_comme(
                    lexème, expr_info_de, expression_pour_type_pointer_info_type);
                transtype_info_de->transformation.type =
                    TypeTransformation::CONVERTIS_VERS_TYPE_CIBLE;
                transtype_info_de->transformation.type_cible = type_pointeur_info_type;
                transtype_info_de->type = type_pointeur_info_type;

                auto appel = assem->crée_appel(
                    inst->lexème,
                    espace->interface_kuri->decl_vérifie_typage_extraction_eini,
                    typeuse.type_rien);
                appel->paramètres_résolus.ajoute(référence_rubrique);
                appel->paramètres_résolus.ajoute(transtype_info_de);

                ajoute_expression(appel);
            }

            return inst;
        }
        case GenreNoeud::INSTRUCTION_POUR:
        {
            return simplifie_boucle_pour(noeud->comme_pour());
        }
        case GenreNoeud::INSTRUCTION_BOUCLE:
        {
            auto boucle = noeud->comme_boucle();
            simplifie(boucle->bloc);
            return boucle;
        }
        case GenreNoeud::INSTRUCTION_RÉPÈTE:
        {
            /*

              boucle {
                corps:
                    ...

                si condition {
                    arrête (implicite)
                }
              }

             */
            auto boucle = noeud->comme_répète();
            simplifie(boucle->condition);
            simplifie(boucle->bloc);

            auto nouvelle_boucle = assem->crée_boucle(noeud->lexème, nullptr);
            nouvelle_boucle->bloc_parent = boucle->bloc_parent;

            auto condition = crée_condition_boucle(nouvelle_boucle,
                                                   GenreNoeud::INSTRUCTION_SAUFSI);
            condition->condition = boucle->condition;

            boucle->bloc->ajoute_expression(condition);

            nouvelle_boucle->bloc = boucle->bloc;
            boucle->substitution = nouvelle_boucle;
            return nouvelle_boucle;
        }
        case GenreNoeud::INSTRUCTION_TANTQUE:
        {
            /*

              boucle {
                si condition {
                    arrête (implicite)
                }

                corps:
                    ...

              }

             */
            auto boucle = noeud->comme_tantque();
            simplifie(boucle->condition);
            simplifie(boucle->bloc);

            auto nouvelle_boucle = assem->crée_boucle(noeud->lexème, nullptr);
            nouvelle_boucle->bloc_parent = boucle->bloc_parent;

            auto condition = crée_condition_boucle(nouvelle_boucle,
                                                   GenreNoeud::INSTRUCTION_SAUFSI);
            condition->condition = boucle->condition;

            boucle->bloc->expressions->ajoute_au_début(condition);

            nouvelle_boucle->bloc = boucle->bloc;
            boucle->substitution = nouvelle_boucle;
            return nouvelle_boucle;
        }
        case GenreNoeud::DIRECTIVE_CORPS_BOUCLE:
        {
            assert(!m_substitutions_boucles_pour.est_vide());
            auto &données = m_substitutions_boucles_pour.haut();
            noeud->substitution = données.corps_boucle;
            /* Le nouveau bloc parent du bloc originel de la boucle doit être le bloc parent de
             * l'instruction qu'il remplace pour que les instructions « diffère » fonctionnent
             * proprement. */
            données.corps_boucle->bloc_parent = noeud->bloc_parent;
            return noeud;
        }
        case GenreNoeud::EXPRESSION_CONSTRUCTION_TABLEAU:
        {
            auto tableau = noeud->comme_construction_tableau();
            simplifie(tableau->expression);
            return tableau;
        }
        case GenreNoeud::EXPRESSION_CONSTRUCTION_TABLEAU_TYPÉ:
        {
            auto tableau = noeud->comme_construction_tableau_typé();
            simplifie(tableau->expression);
            return tableau;
        }
        case GenreNoeud::EXPRESSION_VIRGULE:
        {
            auto virgule = noeud->comme_virgule();

            POUR (virgule->expressions) {
                simplifie(it);
            }

            return virgule;
        }
        case GenreNoeud::INSTRUCTION_DISCR:
        case GenreNoeud::INSTRUCTION_DISCR_ÉNUM:
        case GenreNoeud::INSTRUCTION_DISCR_UNION:
        {
            auto discr = noeud->comme_discr();
            return simplifie_discr(discr);
        }
        case GenreNoeud::INSTRUCTION_TENTE:
        {
            return simplifie_tente(noeud->comme_tente());
        }
        case GenreNoeud::EXPRESSION_TABLEAU_ARGS_VARIADIQUES:
        {
            auto tableau = noeud->comme_args_variadiques();

            POUR (tableau->expressions) {
                simplifie(it);
            }

            return tableau;
        }
        case GenreNoeud::INSTRUCTION_RETOUR:
        {
            auto retour = noeud->comme_retourne();
            return simplifie_retour(retour);
        }
        case GenreNoeud::INSTRUCTION_RETOUR_MULTIPLE:
        {
            auto retour = noeud->comme_retourne_multiple();
            return simplifie_retour(retour);
        }
        case GenreNoeud::INSTRUCTION_SAUFSI:
        case GenreNoeud::INSTRUCTION_SI:
        {
            return simplifie_instruction_si(noeud->comme_si());
        }
        case GenreNoeud::OPÉRATEUR_COMPARAISON_CHAINÉE:
        {
            return simplifie_comparaison_chainée(noeud->comme_comparaison_chainée());
        }
        case GenreNoeud::EXPRESSION_CONSTRUCTION_STRUCTURE:
        {
            return simplifie_construction_structure(noeud->comme_construction_structure());
        }
        case GenreNoeud::EXPRESSION_APPEL:
        {
            auto appel = noeud->comme_appel();

            auto ancien_site_pour_position_code_source = m_site_pour_position_code_source;
            m_site_pour_position_code_source = appel;

            if (appel->aide_génération_code == CONSTRUIS_OPAQUE) {
                simplifie(appel->paramètres_résolus[0]);
                auto comme = crée_comme_type_cible(
                    appel->lexème, appel->paramètres_résolus[0], appel->type);
                appel->substitution = comme;
                m_site_pour_position_code_source = ancien_site_pour_position_code_source;
                return comme;
            }

            if (appel->aide_génération_code == CONSTRUIS_OPAQUE_DEPUIS_STRUCTURE) {
                return simplifie_construction_opaque_depuis_structure(appel);
            }

            if (appel->aide_génération_code == CONSTRUIS_CHAINE) {
                POUR (appel->paramètres_résolus) {
                    simplifie(it);
                }

                auto temporaire = crée_déclaration_variable(
                    appel->lexème, appel->type, &non_initialisation);
                temporaire->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
                auto ref_temporaire = assem->crée_référence_déclaration(temporaire->lexème,
                                                                        temporaire);
                ajoute_expression(temporaire);

                auto ref_rubrique = assem->crée_référence_rubrique(
                    appel->lexème, ref_temporaire, typeuse.type_ptr_z8, 0);
                auto assignation = assem->crée_assignation_variable(
                    appel->lexème, ref_rubrique, appel->paramètres_résolus[0]);
                ajoute_expression(assignation);

                auto type_chaine = typeuse.type_chaine;
                auto rubrique_taille = type_chaine->rubriques[1];
                auto type_taille = rubrique_taille.type;

                ref_rubrique = assem->crée_référence_rubrique(
                    appel->lexème, ref_temporaire, type_taille, 1);
                assignation = assem->crée_assignation_variable(
                    appel->lexème, ref_rubrique, appel->paramètres_résolus[1]);
                ajoute_expression(assignation);

                appel->substitution = ref_temporaire;
                return appel->substitution;
            }

            if (appel->aide_génération_code == MONOMORPHE_TYPE_OPAQUE) {
                appel->substitution = assem->crée_référence_type(appel->lexème, appel->type);
            }

            if (appel->noeud_fonction_appelée) {
                auto noeud_fonction_appelée = appel->noeud_fonction_appelée;
                if (noeud_fonction_appelée->est_entête_fonction() &&
                    noeud_fonction_appelée->comme_entête_fonction()->possède_drapeau(
                        DrapeauxNoeudFonction::EST_MACRO)) {
                    return développe_macro(noeud_fonction_appelée->comme_entête_fonction(),
                                           appel->paramètres_résolus);
                }

                /* Crée une nouvelle expression pour les références partagées. */
                if (appel->expression->est_référence_déclaration()) {
                    if (appel->expression->comme_référence_déclaration()->déclaration_référée !=
                        appel->noeud_fonction_appelée) {
                        appel->expression = assem->crée_référence_déclaration(
                            appel->lexème,
                            appel->noeud_fonction_appelée->comme_déclaration_symbole());
                    }
                }
                else {
                    /* Crée une nouvelle expression pour les expressions partagées. */
                    if (appel->expression->possède_drapeau(DrapeauxNoeud::EST_RÉUTILISÉ)) {
                        appel->expression = assem->crée_référence_déclaration(
                            appel->lexème,
                            appel->noeud_fonction_appelée->comme_déclaration_symbole());
                    }
                    else {
                        appel->expression->substitution = assem->crée_référence_déclaration(
                            appel->lexème,
                            appel->noeud_fonction_appelée->comme_déclaration_symbole());
                    }
                }
            }
            else {
                simplifie(appel->expression);
            }

            POUR (appel->paramètres_résolus) {
                simplifie(it);
                /* Remplaçons #position_code_source par sa substitution car nous ne les copions
                 * plus. @ConditionCritique */
                if (it && it->possède_drapeau(DrapeauxNoeud::EST_EXPRESSION_DÉFAUT) &&
                    (it->genre == GenreNoeud::DIRECTIVE_INTROSPECTION)) {
                    if (it->substitution) {
                        auto nouveau_it = it->substitution;
                        it->substitution = nullptr;
                        it = nouveau_it;
                    }
                }
            }

            m_site_pour_position_code_source = ancien_site_pour_position_code_source;
            return appel;
        }
        case GenreNoeud::EXPRESSION_ASSIGNATION_VARIABLE:
        {
            auto assignation = noeud->comme_assignation_variable();

            simplifie(assignation->assignée);

            if (assignation->assignée->possède_drapeau(DrapeauxNoeud::ACCES_EST_ENUM_DRAPEAU)) {
                /* NOTE : pour le moment nous ne pouvons déclarer de nouvelle variables ici
                 * pour les valeurs temporaires, et puisque nous ne pouvons pas utiliser
                 * l'expression dans sa substitution, nous modifions l'expression
                 * directement.
                 */
                assignation->expression = simplifie_assignation_énum_drapeau(
                    assignation->assignée, assignation->expression);
            }
            else {
                simplifie(assignation->expression);
            }

            return assignation;
        }
        case GenreNoeud::EXPRESSION_ASSIGNATION_MULTIPLE:
        {
            auto assignation = noeud->comme_assignation_multiple();

            simplifie(assignation->assignées);

            POUR (assignation->données_exprs.plage()) {
                auto expression_fut_simplifiee = false;

                for (auto var : it.variables.plage()) {
                    if (var->possède_drapeau(DrapeauxNoeud::ACCES_EST_ENUM_DRAPEAU)) {
                        /* NOTE : pour le moment nous ne pouvons déclarer de nouvelle variables ici
                         * pour les valeurs temporaires, et puisque nous ne pouvons pas utiliser
                         * l'expression dans sa substitution, nous modifions l'expression
                         * directement. Ceci est plus ou moins correcte, puisque données_expr n'est
                         * censé être que pour la génération de code.
                         */
                        it.expression = simplifie_assignation_énum_drapeau(var, it.expression);
                        expression_fut_simplifiee = true;
                    }
                }

                if (!expression_fut_simplifiee) {
                    simplifie(it.expression);
                }
            }

            return assignation;
        }
        case GenreNoeud::DÉCLARATION_VARIABLE:
        {
            auto déclaration = noeud->comme_déclaration_variable();
            simplifie(déclaration->expression);

            if (!fonction_courante && déclaration->expression &&
                !déclaration->expression->est_non_initialisation() &&
                m_expressions_blocs.taille_données() != 0) {
                auto bloc = assem->crée_bloc_seul(déclaration->lexème, déclaration->bloc_parent);
                auto expressions = m_expressions_blocs.donne_tableau_courant();
                POUR (expressions) {
                    bloc->expressions->ajoute(it);
                }

                auto expression = déclaration->expression;
                if (déclaration->expression->substitution) {
                    expression = déclaration->expression->substitution;
                }

                auto transformation = TransformationType{};
                auto expression_transtypée = expression;
                if (expression->est_comme()) {
                    auto transtypage = expression->comme_comme();
                    transformation = transtypage->transformation;
                    expression_transtypée = transtypage->expression;
                }

                auto méthode = détermine_méthode_construction_globale(expression_transtypée,
                                                                      transformation);
                if (méthode == MéthodeConstructionGlobale::TABLEAU_FIXE_A_CONVERTIR) {
                    expression = expression_transtypée;
                }

                bloc->expressions->ajoute(expression);
                déclaration->bloc_pour_initialisation_globale = bloc;
            }

            return déclaration;
        }
        case GenreNoeud::DÉCLARATION_VARIABLE_MULTIPLE:
        {
            auto déclaration = noeud->comme_déclaration_variable_multiple();
            POUR (déclaration->données_decl.plage()) {
                simplifie(it.expression);
            }
            return déclaration;
        }
        case GenreNoeud::INSTRUCTION_EMPLOIE_CONTEXTE:
        {
            auto emploie_contexte = noeud->comme_emploie_contexte();
            simplifie(emploie_contexte->bloc);

            auto contexte_courant = espace->globale_contexte_programme;
            auto ref_contexte_courant = assem->crée_référence_déclaration(emploie_contexte->lexème,
                                                                          contexte_courant);

            // sauvegarde_contexte := __contexte_fil_principal
            auto sauvegarde_contexte = crée_déclaration_variable(
                emploie_contexte->lexème, contexte_courant->type, ref_contexte_courant);
            sauvegarde_contexte->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
            auto ref_sauvegarde_contexte = assem->crée_référence_déclaration(
                emploie_contexte->lexème, sauvegarde_contexte);
            ajoute_expression(sauvegarde_contexte);

            // __contexte_fil_principal = expr
            auto permute_contexte = assem->crée_assignation_variable(
                emploie_contexte->lexème, ref_contexte_courant, emploie_contexte->expression);
            ajoute_expression(permute_contexte);

            /* Il est possible qu'une instruction de retour se trouve dans le bloc, donc nous
             * devons différer la restauration du contexte :
             *
             * diffère __contexte_fil_principal = sauvegarde_contexte
             */
            auto expression_différée = assem->crée_assignation_variable(
                emploie_contexte->lexème, ref_contexte_courant, ref_sauvegarde_contexte);
            auto inst_diffère = assem->crée_diffère(emploie_contexte->lexème, expression_différée);
            emploie_contexte->bloc->expressions->ajoute_au_début(inst_diffère);

            ajoute_expression(emploie_contexte->bloc);

            return nullptr;
        }
        case GenreNoeud::EXPRESSION_INDEXAGE:
        {
            auto indexage = noeud->comme_indexage();
            simplifie(indexage->opérande_gauche);
            simplifie(indexage->opérande_droite);

            if (indexage->op) {
                indexage->substitution = simplifie_opérateur_binaire(indexage, true);
            }

            return indexage;
        }
        case GenreNoeud::DÉCLARATION_STRUCTURE:
        {
            auto structure = noeud->comme_type_structure();

            POUR (structure->rubriques) {
                if (it.expression_valeur_défaut &&
                    it.expression_valeur_défaut->est_entête_fonction()) {
                    continue;
                }
                simplifie(it.expression_valeur_défaut);
            }

            if (noeud->possède_drapeau(PositionCodeNoeud::DROITE_ASSIGNATION)) {
                structure->substitution = assem->crée_référence_type(
                    structure->lexème, typeuse.type_type_de_données(structure));
                return structure->substitution;
            }

            return structure;
        }
        case GenreNoeud::INSTRUCTION_DIFFÈRE:
        {
            auto inst = noeud->comme_diffère();
            simplifie(inst->expression);
            return inst;
        }
        case GenreNoeud::EXPRESSION_PLAGE:
        {
            auto plage = noeud->comme_plage();
            simplifie(plage->début);
            simplifie(plage->fin);
            return plage;
        }
        case GenreNoeud::EXPANSION_VARIADIQUE:
        {
            auto expr = noeud->comme_expansion_variadique();
            if (expr->type->est_type_type_de_données()) {
                /* Nous avons un type variadique. */
                expr->substitution = assem->crée_référence_type(expr->lexème, expr->type);
            }
            else {
                simplifie(expr->expression);
            }
            return expr;
        }
        case GenreNoeud::INSTRUCTION_EMPL:
        {
            if (!m_dans_fonction) {
                /* Ne simplifie que les expressions empl dans le corps de fonctions. */
                return noeud;
            }

            auto expr_empl = noeud->comme_empl();

            auto déclaration_employée = donne_déclaration_employée(expr_empl->expression);
            if (déclaration_employée->est_déclaration_type() ||
                déclaration_employée != expr_empl->expression) {
                /* N'inclus pas les instructions `empl MonType` ou `empl variable` car ce n'est pas
                 * à être géré dans la RI : ces déclarations ne sont utiles que pour la validation
                 * sémantique. */
                return nullptr;
            }

            simplifie(expr_empl->expression);
            /* empl n'est pas géré dans la RI. */
            expr_empl->substitution = expr_empl->expression;
            return expr_empl->substitution;
        }
        case GenreNoeud::EXPRESSION_MÉMOIRE:
        {
            auto expr_mémoire = noeud->comme_mémoire();
            simplifie(expr_mémoire->expression);

            auto expr_déréférencée = expr_mémoire->expression;
            if (expr_déréférencée->est_référence_déclaration() ||
                expr_déréférencée->est_référence_rubrique()) {
                return expr_mémoire;
            }

            auto temporaire = crée_déclaration_variable(
                expr_déréférencée->lexème, expr_déréférencée->type, expr_déréférencée);
            temporaire->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
            auto ref_temporaire = assem->crée_référence_déclaration(temporaire->lexème,
                                                                    temporaire);
            ajoute_expression(temporaire);

            auto nouvelle_mémoire = assem->crée_mémoire(expr_mémoire->lexème, ref_temporaire);
            nouvelle_mémoire->type = expr_mémoire->type;

            expr_mémoire->substitution = nouvelle_mémoire;

            return expr_mémoire->substitution;
        }
        case GenreNoeud::DIRECTIVE_INTROSPECTION:
        {
            if (noeud->ident == ID::chemin_de_ce_fichier) {
                auto &compilatrice = espace->compilatrice();
                auto littérale_chaine = assem->crée_littérale_chaine(noeud->lexème);
                littérale_chaine->drapeaux |=
                    DrapeauxNoeud::LEXÈME_EST_RÉUTILISÉ_POUR_SUBSTITUTION;
                auto fichier = espace->fichier(noeud->lexème->fichier);
                littérale_chaine->valeur = compilatrice.gérante_chaine->ajoute_chaine(
                    fichier->chemin());
                littérale_chaine->type = typeuse.type_chaine;
                noeud->substitution = littérale_chaine;
            }
            else if (noeud->ident == ID::chemin_de_ce_module) {
                auto &compilatrice = espace->compilatrice();
                auto littérale_chaine = assem->crée_littérale_chaine(noeud->lexème);
                littérale_chaine->drapeaux |=
                    DrapeauxNoeud::LEXÈME_EST_RÉUTILISÉ_POUR_SUBSTITUTION;
                auto fichier = espace->fichier(noeud->lexème->fichier);
                littérale_chaine->valeur = compilatrice.gérante_chaine->ajoute_chaine(
                    fichier->module->chemin());
                littérale_chaine->type = typeuse.type_chaine;
                noeud->substitution = littérale_chaine;
            }
            else if (noeud->ident == ID::nom_de_cette_fonction) {
                assert(fonction_courante);
                auto &compilatrice = espace->compilatrice();
                auto littérale_chaine = assem->crée_littérale_chaine(noeud->lexème);
                littérale_chaine->drapeaux |=
                    DrapeauxNoeud::LEXÈME_EST_RÉUTILISÉ_POUR_SUBSTITUTION;
                littérale_chaine->valeur = compilatrice.gérante_chaine->ajoute_chaine(
                    fonction_courante->ident->nom);
                littérale_chaine->type = typeuse.type_chaine;
                noeud->substitution = littérale_chaine;
            }
            else if (noeud->ident == ID::type_de_cette_fonction ||
                     noeud->ident == ID::type_de_cette_structure) {
                noeud->substitution = assem->crée_référence_type(noeud->lexème, noeud->type);
                noeud->substitution->aide_génération_code = EXPRESSION_TYPE_VIENT_DE_TYPE_DE;
            }
            else if (noeud->ident == ID::position_code_source) {
                simplifie_position_code_source(noeud->comme_directive_instrospection());
            }

            return noeud->substitution;
        }
        case GenreNoeud::EXPRESSION_TYPE_TABLEAU_FIXE:
        case GenreNoeud::EXPRESSION_TYPE_TABLEAU_DYNAMIQUE:
        case GenreNoeud::EXPRESSION_TYPE_TRANCHE:
        case GenreNoeud::EXPRESSION_TYPE_FONCTION:
        {
            noeud->substitution = assem->crée_référence_type(noeud->lexème, noeud->type);
            return noeud->substitution;
        }
        case GenreNoeud::EXPRESSION_SÉLECTION:
        {
            auto sélection = noeud->comme_sélection();
            simplifie(sélection->condition);
            simplifie(sélection->si_vrai);
            simplifie(sélection->si_faux);
            return sélection;
        }
        case GenreNoeud::DIRECTIVE_EXÉCUTE:
        {
            auto exécute = noeud->comme_exécute();
            if (exécute->substitution) {
                simplifie(exécute->substitution);
            }
            return exécute->substitution;
        }
        case GenreNoeud::DIRECTIVE_INSÈRE:
        {
            auto exécute = noeud->comme_exécute();
            if (exécute->substitution) {
                simplifie(exécute->substitution);
            }
            return exécute->substitution;
        }
        case GenreNoeud::RÉFÉRENCE_OPÉRATEUR_BINAIRE:
        {
            auto référence = noeud->comme_référence_opérateur_binaire();
            référence->substitution = assem->crée_référence_déclaration(référence->lexème,
                                                                        référence->op->decl);
            return référence->substitution;
        }
        case GenreNoeud::RÉFÉRENCE_OPÉRATEUR_UNAIRE:
        {
            auto référence = noeud->comme_référence_opérateur_unaire();
            référence->substitution = assem->crée_référence_déclaration(
                référence->lexème, référence->op->déclaration);
            return référence->substitution;
        }
        case GenreNoeud::DÉCLARATION_ÉNUM:
        case GenreNoeud::ERREUR:
        case GenreNoeud::ENUM_DRAPEAU:
        CAS_POUR_NOEUDS_TYPES_FONDAMENTAUX:
        case GenreNoeud::DÉCLARATION_UNION:
        case GenreNoeud::DÉCLARATION_OPAQUE:
        case GenreNoeud::EXPRESSION_INFO_DE:
        case GenreNoeud::EXPRESSION_INIT_DE:
        case GenreNoeud::EXPRESSION_LITTÉRALE_BOOLÉEN:
        case GenreNoeud::EXPRESSION_LITTÉRALE_CARACTÈRE:
        case GenreNoeud::EXPRESSION_LITTÉRALE_CHAINE:
        case GenreNoeud::EXPRESSION_LITTÉRALE_NOMBRE_ENTIER:
        case GenreNoeud::EXPRESSION_LITTÉRALE_NOMBRE_RÉEL:
        case GenreNoeud::EXPRESSION_LITTÉRALE_NUL:
        case GenreNoeud::EXPRESSION_RÉFÉRENCE_TYPE:
        case GenreNoeud::INSTRUCTION_NON_INITIALISATION:
        case GenreNoeud::INSTRUCTION_CHARGE:
        case GenreNoeud::INSTRUCTION_IMPORTE:
        case GenreNoeud::INSTRUCTION_ARRÊTE:
        case GenreNoeud::INSTRUCTION_CONTINUE:
        case GenreNoeud::INSTRUCTION_REPRENDS:
        case GenreNoeud::ARRÊT_DÉBUG:
        /* NOTE : taille_de doit persister jusque dans la RI. */
        case GenreNoeud::EXPRESSION_TAILLE_DE:
        {
            return noeud;
        }
    }

    return noeud;
}

NoeudDéclarationVariable *Simplificatrice::crée_déclaration_variable(const Lexème *lexème,
                                                                     NoeudDéclarationType *type,
                                                                     NoeudExpression *expression)
{
    auto ident = donne_identifiant_pour_variable();
    return assem->crée_déclaration_variable(lexème, type, ident, expression);
}

NoeudComme *Simplificatrice::crée_comme_type_cible(const Lexème *lexème,
                                                   NoeudExpression *expression,
                                                   NoeudDéclarationType *type)
{
    auto résultat = assem->crée_comme(lexème, expression, nullptr);
    résultat->type = type;
    résultat->drapeaux |= DrapeauxNoeud::TRANSTYPAGE_IMPLICITE;
    résultat->transformation = {TypeTransformation::CONVERTIS_VERS_TYPE_CIBLE, type};
    return résultat;
}

IdentifiantCode *Simplificatrice::donne_identifiant_pour_variable()
{
    if (!fonction_courante) {
        return nullptr;
    }

    auto nom_base = kuri::chaine_statique("");
    if (fonction_courante->ident) {
        nom_base = fonction_courante->ident->nom;
    }
    else {
        nom_base = "fonction";
    }

    auto nom = enchaine("tmp_", nom_base, "_", m_nombre_variables);
    m_nombre_variables++;

    auto table_identifiant = espace->compilatrice().table_identifiants.verrou_écriture();
    return table_identifiant->identifiant_pour_nouvelle_chaine(nom);
}

NoeudExpression *Simplificatrice::simplifie_boucle_pour(NoeudPour *inst)
{
    simplifie(inst->expression);
    simplifie(inst->bloc);
    simplifie(inst->bloc_sansarrêt);
    simplifie(inst->bloc_sinon);

    if (inst->aide_génération_code == BOUCLE_POUR_OPÉRATEUR) {
        return simplifie_boucle_pour_opérateur(inst);
    }

    auto it = inst->decl_it;
    auto indice_it = inst->decl_indice_it;
    auto expression_iteree = inst->expression;
    auto bloc_sans_arrêt = inst->bloc_sansarrêt;
    auto bloc_sinon = inst->bloc_sinon;

    auto boucle = assem->crée_boucle(inst->lexème, nullptr);
    boucle->ident = it->ident;
    boucle->bloc_parent = inst->bloc_parent;
    boucle->bloc = inst->bloc;
    boucle->bloc_sansarrêt = bloc_sans_arrêt;
    boucle->bloc_sinon = bloc_sinon;

    auto type_indice_it = indice_it->type;
    auto zero = assem->crée_littérale_entier(indice_it->lexème, type_indice_it, 0);

    auto ref_it = assem->crée_référence_déclaration(it->lexème, it);
    auto ref_indice = assem->crée_référence_déclaration(it->lexème, indice_it);

    /* Ajoute les déclarations de ces variables dans le bloc précédent. */
    ajoute_expression(it);
    ajoute_expression(indice_it);

    auto bloc_inc = assem->crée_bloc_seul(nullptr, boucle->bloc_parent);

    auto condition = crée_condition_boucle(boucle, GenreNoeud::INSTRUCTION_SI);

    boucle->bloc_inc = bloc_inc;

    auto const inverse_boucle = inst->lexème_op == GenreLexème::SUPERIEUR;

    auto type_itéré = expression_iteree->type->est_type_opaque() ?
                          expression_iteree->type->comme_type_opaque()->type_opacifié :
                          expression_iteree->type;
    expression_iteree->type = type_itéré;

    /* boucle */

    switch (inst->aide_génération_code) {
        case GÉNÈRE_BOUCLE_PLAGE:
        case GÉNÈRE_BOUCLE_PLAGE_IMPLICITE:
        {
            /*

              pour 0 ... 10 {
                corps
              }

              it := 0
              indice_it := 0
              itérations := (10 - 0) + 1

              boucle {
                si itérations == 0 {
                    arrête
                }

                corps:
                  ...

                incrémente:
                    it = it + 1
                    indice_it = indice_it + 1
                    itérations -= 1
              }

             */

            NoeudExpression *expr_début = nullptr;
            NoeudExpression *expr_fin = nullptr;

            if (inst->aide_génération_code == GÉNÈRE_BOUCLE_PLAGE_IMPLICITE) {
                // 0 ... expr - 1
                expr_début = assem->crée_littérale_entier(
                    expression_iteree->lexème, expression_iteree->type, 0);

                auto valeur_un = assem->crée_littérale_entier(
                    expression_iteree->lexème, expression_iteree->type, 1);
                expr_fin = assem->crée_expression_binaire(
                    expression_iteree->lexème,
                    expression_iteree->type->table_opérateurs->opérateur_sst,
                    expression_iteree,
                    valeur_un);
            }
            else {
                auto expr_plage = expression_iteree->comme_plage();
                expr_début = expr_plage->début;
                expr_fin = expr_plage->fin;
            }

            /* Calcul le nombre d'itérations pour se prémunir des débordements pour les types
             * d'entiers naturels.
             * Nombre d'itérations = (fin - début) + 1
             */
            NoeudExpression *nombre_iterations = assem->crée_expression_binaire(
                expression_iteree->lexème,
                expression_iteree->type->table_opérateurs->opérateur_sst,
                expr_fin,
                expr_début);

            auto valeur_un = assem->crée_littérale_entier(
                expression_iteree->lexème, expression_iteree->type, 1);
            nombre_iterations = assem->crée_expression_binaire(
                expression_iteree->lexème,
                expression_iteree->type->table_opérateurs->opérateur_ajt,
                nombre_iterations,
                valeur_un);

            /* condition */
            if (inverse_boucle) {
                std::swap(expr_début, expr_fin);
            }

            /* Initialise la variable d'itération. */
            it->expression = expr_début;

            auto op_comp = indice_it->type->table_opérateurs->opérateur_seg;
            condition->condition = assem->crée_expression_binaire(
                inst->lexème, op_comp, ref_indice, nombre_iterations);
            boucle->bloc->expressions->ajoute_au_début(condition);

            /* suivant */
            if (inverse_boucle) {
                auto inc_it = assem->crée_decrementation(ref_it->lexème, ref_it);
                bloc_inc->ajoute_expression(inc_it);
            }
            else {
                auto inc_it = assem->crée_incrementation(ref_it->lexème, ref_it);
                bloc_inc->ajoute_expression(inc_it);
            }

            auto inc_it = assem->crée_incrementation(ref_indice->lexème, ref_indice);
            bloc_inc->ajoute_expression(inc_it);

            break;
        }
        case GÉNÈRE_BOUCLE_TABLEAU:
        {
            /*

              pour chn {
                corps
              }

              indice_it := 0
              boucle {
                si indice_it >= chn.taille {
                    arrête
                }

                it := chn.pointeur[indice_it]

                corps:
                  ...

                incrémente:
                    indice_it = indice_it + 1
              }

             */

            /* condition */
            auto expr_taille = NoeudExpression::nul();
            auto type_taille_tableau = typeuse.type_taille_tableau;

            if (type_itéré->est_type_tableau_fixe()) {
                auto taille_tableau = type_itéré->comme_type_tableau_fixe()->taille;
                expr_taille = assem->crée_littérale_entier(
                    inst->lexème, type_taille_tableau, static_cast<uint64_t>(taille_tableau));
            }
            else {
                expr_taille = assem->crée_référence_rubrique(
                    inst->lexème, expression_iteree, type_taille_tableau, 1);
            }

            condition->condition = assem->crée_expression_binaire(
                inst->lexème,
                type_taille_tableau->table_opérateurs->opérateur_seg,
                ref_indice,
                expr_taille);

            auto expr_pointeur = NoeudExpression::nul();

            auto type_compose = type_itéré->comme_type_composé();

            if (type_itéré->est_type_tableau_fixe()) {
                auto indexage = assem->crée_indexage(inst->lexème, expression_iteree, zero, true);

                expr_pointeur = crée_prise_adresse(
                    assem, inst->lexème, indexage, typeuse.type_pointeur_pour(indexage->type));
            }
            else {
                expr_pointeur = assem->crée_référence_rubrique(
                    inst->lexème, expression_iteree, type_compose->rubriques[0].type, 0);
            }

            NoeudExpression *expr_indice = ref_indice;

            if (inverse_boucle) {
                expr_indice = assem->crée_expression_binaire(
                    inst->lexème,
                    ref_indice->type->table_opérateurs->opérateur_sst,
                    expr_taille,
                    ref_indice);
                expr_indice = assem->crée_expression_binaire(
                    inst->lexème,
                    ref_indice->type->table_opérateurs->opérateur_sst,
                    expr_indice,
                    assem->crée_littérale_entier(ref_indice->lexème, ref_indice->type, 1));
            }

            auto indexage = assem->crée_indexage(inst->lexème, expr_pointeur, expr_indice, true);
            NoeudExpression *expression_assignee = indexage;

            if (inst->prends_pointeur) {
                auto prise_adresse = assem->crée_prise_adresse(it->lexème, indexage);
                prise_adresse->type = it->type;

                expression_assignee = prise_adresse;
            }

            auto assign_it = assem->crée_assignation_variable(
                inst->lexème, ref_it, expression_assignee);

            /* Inverse l'ordre puisque nous les ajoutons au début. */
            boucle->bloc->expressions->ajoute_au_début(assign_it);
            boucle->bloc->expressions->ajoute_au_début(condition);

            /* incrémente */
            auto inc_it = assem->crée_incrementation(ref_indice->lexème, ref_indice);
            bloc_inc->ajoute_expression(inc_it);
            break;
        }
        case BOUCLE_POUR_OPÉRATEUR:
        {
            assert(false);
            break;
        }
    }

    inst->substitution = boucle;
    return boucle;
}

NoeudExpression *Simplificatrice::simplifie_boucle_pour_opérateur(NoeudPour *inst)
{
    auto corps_opérateur_pour = inst->corps_opérateur_pour;

    auto bloc_substitution = assem->crée_bloc_seul(corps_opérateur_pour->bloc->lexème,
                                                   inst->bloc_parent);

    /* Crée une variable temporaire pour l'expression itérée. Si l'expression est par exemple un
     * appel, il sera toujours évalué, menant potentiellement à une boucle infinie. */
    auto temporaire = crée_déclaration_variable(
        inst->expression->lexème, inst->expression->type, inst->expression);
    temporaire->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
    auto ref_temporaire = assem->crée_référence_déclaration(temporaire->lexème, temporaire);
    bloc_substitution->ajoute_expression(temporaire);

    /* Ajoute les déclarations des variables d'itération dans le corps du bloc pour que la RI les
     * trouve avant de générer le code des références. */
    bloc_substitution->ajoute_expression(inst->decl_it);
    bloc_substitution->ajoute_expression(inst->decl_indice_it);
    bloc_substitution->ajoute_expression(corps_opérateur_pour->bloc);

    /* Substitutions manuelles. */
    auto entête = corps_opérateur_pour->entête;
    auto param = entête->paramètre_entrée(0);

    SubstitutionBouclePourOpérée substitution_manuelle;
    substitution_manuelle.référence_paramètre = ref_temporaire;
    substitution_manuelle.param = param;
    substitution_manuelle.corps_boucle = inst->bloc;

    m_substitutions_boucles_pour.empile(substitution_manuelle);
    simplifie(inst->corps_opérateur_pour);
    m_substitutions_boucles_pour.dépile();

    inst->substitution = bloc_substitution;
    return inst;
}

static void rassemble_opérations_chainées(EspaceDeTravail &espace,
                                          NoeudExpression *racine,
                                          kuri::tableau<NoeudExpressionBinaire> &comparaisons)
{
    auto expr_bin = racine->comme_expression_binaire();
    auto opérande_gauche = expr_bin->opérande_gauche;

    auto transtypage_à_transférer = NoeudComme::nul();

    if (opérande_gauche->est_comme()) {
        auto transtypage = opérande_gauche->comme_comme();

        if (transtypage->expression->est_expression_binaire()) {
            /* Dans l'expression a < b < c, l'expression (a < b) est devenue ((a < b) comme type)
             * car b doit être transtypé pour être comparé à c. */
            assert(transtypage->possède_drapeau(DrapeauxNoeud::TRANSTYPAGE_IMPLICITE));
            auto expression_binaire = transtypage->expression->comme_expression_binaire();

            if (est_opérateur_comparaison(expression_binaire->lexème->genre)) {
                transtypage_à_transférer = transtypage;
                opérande_gauche = transtypage->expression;
            }
        }
    }

    if (est_opérateur_comparaison(opérande_gauche->lexème->genre)) {
        rassemble_opérations_chainées(espace, opérande_gauche, comparaisons);

        auto expr_opérande = opérande_gauche->comme_expression_binaire();

        auto comparaison = NoeudExpressionBinaire{};
        comparaison.lexème = expr_bin->lexème;
        auto opérande_droite = expr_opérande->opérande_droite;
        if (transtypage_à_transférer) {
            transtypage_à_transférer->expression = opérande_droite;
            opérande_droite = transtypage_à_transférer;
            transtypage_à_transférer = nullptr;
        }
        comparaison.opérande_gauche = opérande_droite;
        comparaison.opérande_droite = expr_bin->opérande_droite;
        comparaison.op = expr_bin->op;
        comparaison.permute_opérandes = expr_bin->permute_opérandes;

        comparaisons.ajoute(comparaison);
    }
    else {
        auto comparaison = NoeudExpressionBinaire{};
        comparaison.lexème = expr_bin->lexème;
        comparaison.opérande_gauche = opérande_gauche;
        comparaison.opérande_droite = expr_bin->opérande_droite;
        comparaison.op = expr_bin->op;
        comparaison.permute_opérandes = expr_bin->permute_opérandes;

        comparaisons.ajoute(comparaison);
    }

    assert(transtypage_à_transférer == nullptr);
}

NoeudExpression *Simplificatrice::crée_expression_pour_op_chainée(
    kuri::tableau<NoeudExpressionBinaire> &comparaisons, Lexème const *lexème_op_logique)
{
    kuri::pile<NoeudExpression *> exprs;

    for (auto i = comparaisons.taille() - 1; i >= 0; --i) {
        auto &it = comparaisons[i];
        simplifie(it.opérande_gauche);
        simplifie(it.opérande_droite);
        exprs.empile(simplifie_opérateur_binaire(&it, true));
    }

    if (exprs.taille() == 1) {
        return exprs.dépile();
    }

    auto résultat = NoeudExpression::nul();

    while (true) {
        auto a = exprs.dépile();
        auto b = exprs.dépile();

        auto et = assem->crée_expression_logique(lexème_op_logique, a, b);

        if (exprs.est_vide()) {
            résultat = et;
            break;
        }

        exprs.empile(et);
    }

    return résultat;
}

void Simplificatrice::corrige_bloc_pour_assignation(NoeudExpression *expr,
                                                    NoeudExpression *ref_temp)
{
    if (!expr) {
        return;
    }

    if (expr->est_bloc()) {
        auto bloc = expr->comme_bloc();

        auto di = bloc->expressions->dernier_élément();
        if (di->est_retourne()) {
            return;
        }

        di = assem->crée_assignation_variable(di->lexème, ref_temp, di);
        bloc->expressions->supprime_dernier();
        bloc->ajoute_expression(di);
    }
    else if (expr->est_si()) {
        auto si = expr->comme_si();
        corrige_bloc_pour_assignation(si->bloc_si_vrai, ref_temp);
        corrige_bloc_pour_assignation(si->bloc_si_faux, ref_temp);
    }
    else if (expr->est_saufsi()) {
        auto si = expr->comme_saufsi();
        corrige_bloc_pour_assignation(si->bloc_si_vrai, ref_temp);
        corrige_bloc_pour_assignation(si->bloc_si_faux, ref_temp);
    }
    else {
        assert_rappel(false, [&]() {
            dbg() << "Expression invalide pour la simplification de l'assignation implicite "
                     "d'un bloc si !\n"
                  << erreur::imprime_site(*espace, expr);
        });
    }
}

NoeudExpression *Simplificatrice::simplifie_comparaison_chainée(NoeudExpressionBinaire *comp)
{
    auto comparaisons = kuri::tableau<NoeudExpressionBinaire>();
    rassemble_opérations_chainées(*espace, comp, comparaisons);

    /*
      a <= b <= c

      a <= b && b <= c && c <= d

      &&
        &&
          a <= b
          b <= c
        c <= d
     */

    static const Lexème lexème_et = {",", {}, GenreLexème::ESP_ESP, 0, 0, 0};
    comp->substitution = crée_expression_pour_op_chainée(comparaisons, &lexème_et);
    return comp;
}

NoeudExpression *Simplificatrice::crée_retourne_union_via_rien(
    NoeudDéclarationEntêteFonction *entête,
    NoeudBloc *bloc_d_insertion,
    Lexème const *lexème_référence)
{
    auto type_sortie = entête->type->comme_type_fonction()->type_sortie->comme_type_union();

    auto param_sortie = entête->param_sortie;
    auto ref_param_sortie = assem->crée_référence_déclaration(lexème_référence, param_sortie);

    auto type_union = type_sortie;

    auto info_rubrique = donne_rubrique_pour_type(type_union, typeuse.type_rien);
    assert(info_rubrique.has_value());
    auto indice_rubrique = uint32_t(info_rubrique->indice_rubrique);

    auto ref_rubrique = assem->crée_référence_rubrique(
        lexème_référence, ref_param_sortie, typeuse.type_z32, 1);
    auto valeur_indice = assem->crée_littérale_entier(
        lexème_référence, typeuse.type_z32, indice_rubrique + 1);

    auto assignation = assem->crée_assignation_variable(
        lexème_référence, ref_rubrique, valeur_indice);

    auto retourne = assem->crée_retourne(lexème_référence, ref_param_sortie);
    retourne->bloc_parent = bloc_d_insertion;

    bloc_d_insertion->ajoute_expression(assignation);
    bloc_d_insertion->ajoute_expression(retourne);

    return retourne;
}

/* Les retours sont simplifiés sous forme d'un chargement pour les retours simples. */
NoeudExpression *Simplificatrice::simplifie_retour(NoeudInstructionRetour *inst)
{
    if (inst->aide_génération_code == RETOURNE_UNE_UNION_VIA_RIEN) {
        auto bloc = assem->crée_bloc_seul(inst->lexème, inst->bloc_parent);
        crée_retourne_union_via_rien(fonction_courante, bloc, inst->lexème);
        inst->substitution = bloc;
        return bloc;
    }

    /* Nous n'utilisons pas le type de la fonction_courante car elle peut être nulle dans le cas où
     * nous avons un #test. */
    auto type_sortie = inst->type;
    if (type_sortie->est_type_rien()) {
        return inst;
    }

    simplifie(inst->expression);

    if (inst->expression->est_assignation_variable()) {
        inst->expression->substitution =
            inst->expression->comme_assignation_variable()->expression;
    }

    return inst;
}

/* Les retours sont simplifiés sous forme d'assignations des valeurs de retours. */
NoeudExpression *Simplificatrice::simplifie_retour(NoeudInstructionRetourMultiple *inst)
{
    /* Nous n'utilisons pas le type de la fonction_courante car elle peut être nulle dans le cas où
     * nous avons un #test. */
    assert(!inst->type->est_type_rien());

    /* Crée une assignation pour chaque sortie. */
    POUR (inst->données_exprs.plage()) {
        simplifie(it.expression);

        /* Les variables sont les déclarations des paramètres, donc crée des références. */
        for (auto &var : it.variables.plage()) {
            var = assem->crée_référence_déclaration(var->lexème,
                                                    var->comme_déclaration_variable());
        }
    }

    auto assignation = assem->crée_assignation_multiple(inst->lexème, nullptr, inst->expression);
    assignation->données_exprs = std::move(inst->données_exprs);

    auto expression_retournée = assem->crée_référence_déclaration(
        fonction_courante->param_sortie->lexème, fonction_courante->param_sortie);
    auto retour = assem->crée_retourne(inst->lexème, expression_retournée);

    ajoute_expression(assignation);

    inst->substitution = retour;
    return retour;
}

NoeudExpression *Simplificatrice::simplifie_construction_structure(
    NoeudExpressionConstructionStructure *construction)
{
    POUR (construction->paramètres_résolus) {
        simplifie(it);
    }

    if (construction->type->est_type_union()) {
        return simplifie_construction_union(construction);
    }

    return simplifie_construction_structure_impl(construction);
}

NoeudExpressionAppel *Simplificatrice::crée_appel_fonction_init(
    Lexème const *lexème, NoeudExpression *expression_à_initialiser)
{
    auto type_expression = expression_à_initialiser->type;
    auto fonction_init = crée_entête_pour_initialisation_type(type_expression, assem, typeuse);

    auto prise_adresse = crée_prise_adresse(
        assem, lexème, expression_à_initialiser, typeuse.type_pointeur_pour(type_expression));
    auto appel = assem->crée_appel(lexème, fonction_init, typeuse.type_rien);
    appel->paramètres_résolus.ajoute(prise_adresse);

    return appel;
}

NoeudExpression *Simplificatrice::simplifie_expression_logique(NoeudExpressionLogique *logique)
{
    // À FAIRE : simplifie les accès à des énum_drapeaux dans les expressions || ou &&,
    // il faudra également modifier la RI pour prendre en compte la substitution
    if (logique->possède_drapeau(PositionCodeNoeud::DROITE_CONDITION)) {
        simplifie(logique->opérande_gauche);
        simplifie(logique->opérande_droite);
        return logique;
    }

    /* Simplifie comme GCC pour les assignations
     * a := b && c ->  x := b; si x == vrai { x = c; }; a := x;
     * a := b || c ->  x := b; si x == faux { x = c; }; a := x;
     */

    auto gauche = logique->opérande_gauche;
    auto droite = logique->opérande_droite;

    simplifie(gauche);
    gauche = simplifie_expression_pour_expression_logique(gauche);

    auto déclaration = crée_déclaration_variable(gauche->lexème, gauche->type, gauche);
    déclaration->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
    ajoute_expression(déclaration);

    /* Utilisation d'un lexème spécifique pour la RI, qui pour les conditions des expressions-si se
     * base sur le lexème... */
    auto const lexème = logique->lexème;
    auto lexème_référence = m_contexte->lexèmes_extra->crée_lexème(
        lexème, GenreLexème::CHAINE_CARACTERE, "");
    auto référence = assem->crée_référence_déclaration(lexème_référence, déclaration);

    auto bloc_parent = logique->bloc_parent;
    auto inst_si = (lexème->genre == GenreLexème::BARRE_BARRE) ?
                       assem->crée_saufsi(lexème, référence) :
                       assem->crée_si(lexème, référence);
    ajoute_expression(inst_si);

    auto bloc = assem->crée_bloc_seul(lexème, bloc_parent);
    inst_si->bloc_si_vrai = bloc;

    droite = simplifie_expression_pour_expression_logique(droite);
    auto assignation = assem->crée_assignation_variable(lexème, référence, droite);
    bloc->ajoute_expression(assignation);

    /* Simplifie le nouveau bloc, et non juste l'opérande droite, afin que les expressions générées
     * par la simplification de ladite opérande s'y retrouve. */
    simplifie(bloc);

    logique->substitution = référence;
    return logique->substitution;
}

NoeudExpression *Simplificatrice::simplifie_expression_pour_expression_logique(
    NoeudExpression *expression)
{
    auto type_condition = expression->type;
    const Type *type_primitif = type_condition;
    if (type_condition->genre != GenreNoeud::ENUM_DRAPEAU) {
        type_primitif = donne_type_primitif(type_condition);
    }

    switch (type_primitif->genre) {
        case GenreNoeud::ENTIER_NATUREL:
        case GenreNoeud::ENTIER_RELATIF:
        case GenreNoeud::ENTIER_CONSTANT:
        {
            /* x -> x != 0 */
            auto zéro = assem->crée_littérale_entier(expression->lexème, type_condition, 0);
            auto op = type_primitif->table_opérateurs->opérateur_dif;
            return assem->crée_expression_binaire(expression->lexème, op, expression, zéro);
        }
        case GenreNoeud::ENUM_DRAPEAU:
        case GenreNoeud::BOOL:
        {
            return expression;
        }
        case GenreNoeud::FONCTION:
        case GenreNoeud::POINTEUR:
        {
            /* x -> x != nul */
            auto zéro = assem->crée_littérale_nul(expression->lexème);
            zéro->type = type_condition;

            auto &registre = espace->opérateurs;
            registre->ajoute_opérateurs_basiques_au_besoin(typeuse, type_condition);

            auto op = type_primitif->table_opérateurs->opérateur_dif;
            return assem->crée_expression_binaire(expression->lexème, op, expression, zéro);
        }
        case GenreNoeud::EINI:
        {
            /* x -> x.pointeur != nul */
            auto ref_pointeur = assem->crée_référence_rubrique(
                expression->lexème, expression, typeuse.type_ptr_rien, 0);
            auto zéro = assem->crée_littérale_nul(expression->lexème);
            zéro->type = typeuse.type_ptr_rien;
            auto op = zéro->type->table_opérateurs->opérateur_dif;
            return assem->crée_expression_binaire(expression->lexème, op, ref_pointeur, zéro);
        }
        case GenreNoeud::CHAINE:
        case GenreNoeud::TABLEAU_DYNAMIQUE:
        case GenreNoeud::TYPE_TRANCHE:
        {
            /* x -> x.taille != 0 */
            auto ref_taille = assem->crée_référence_rubrique(
                expression->lexème, expression, typeuse.type_taille_tableau, 1);
            auto zéro = assem->crée_littérale_entier(
                expression->lexème, typeuse.type_taille_tableau, 0);
            auto op = zéro->type->table_opérateurs->opérateur_dif;
            return assem->crée_expression_binaire(expression->lexème, op, ref_taille, zéro);
        }
        default:
        {
            assert_rappel(false, [&]() {
                dbg() << "Type non géré pour la génération d'une condition d'une branche : "
                      << chaine_type(type_condition);
            });
            break;
        }
    }

    return nullptr;
}

NoeudExpression *Simplificatrice::simplifie_tente(NoeudInstructionTente *inst)
{
    simplifie(inst->expression_appelée);
    if (inst->bloc) {
        simplifie(inst->bloc);
    }

    auto lexème = inst->lexème;
    auto expression_tentée = inst->expression_appelée;

    if (expression_tentée->type->est_type_erreur()) {
        /* tmp := expression_tentée */
        auto type_erreur = expression_tentée->type->comme_type_erreur();
        auto déclaration_erreur = crée_déclaration_variable(
            lexème, type_erreur, expression_tentée);
        déclaration_erreur->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
        ajoute_expression(déclaration_erreur);
        auto référence_erreur = assem->crée_référence_déclaration(lexème, déclaration_erreur);

        /* si tmp != 0 */
        auto zéro = assem->crée_littérale_entier(lexème, type_erreur, 0);
        auto op = type_erreur->table_opérateurs->opérateur_dif;
        assert(op);
        auto comparaison = assem->crée_expression_binaire(lexème, op, référence_erreur, zéro);

        auto branche = assem->crée_si(lexème, comparaison);
        ajoute_expression(branche);

        if (inst->expression_piégée == nullptr) {
            /* piége nonatteignable -> panique */
            auto bloc = assem->crée_bloc_seul(inst->lexème, inst->bloc_parent);
            branche->bloc_si_vrai = bloc;

            auto panique = espace->interface_kuri->decl_panique_erreur;
            assert(panique);

            auto appel = assem->crée_appel(inst->lexème, panique, typeuse.type_rien);
            bloc->ajoute_expression(appel);
        }
        else {
            branche->bloc_si_vrai = inst->bloc;

            /* expression_piégée = tmp */
            auto déclaration_piège = inst->expression_piégée->comme_référence_déclaration()
                                         ->déclaration_référée->comme_déclaration_variable();
            déclaration_piège->expression = référence_erreur;
            inst->bloc->expressions->ajoute_au_début(déclaration_piège);
        }

        if (inst->possède_drapeau(PositionCodeNoeud::DROITE_ASSIGNATION)) {
            inst->substitution = référence_erreur;
        }
        return inst->substitution;
    }

    if (expression_tentée->type->est_type_union()) {
        auto type_union = expression_tentée->type->comme_type_union();
        auto indice_rubrique_erreur = 0u;
        auto indice_rubrique_variable = 1u;
        auto type_erreur = NoeudDéclarationType::nul();
        auto type_variable = NoeudDéclarationType::nul();

        if (type_union->rubriques[0].type->est_type_erreur()) {
            type_erreur = type_union->rubriques[0].type;
            type_variable = type_union->rubriques[1].type;
        }
        else {
            type_erreur = type_union->rubriques[1].type;
            type_variable = type_union->rubriques[0].type;
            indice_rubrique_erreur = 1u;
            indice_rubrique_variable = 0u;
        }

        /* tmp := expression_tentée */
        auto déclaration_erreur = crée_déclaration_variable(lexème, type_union, expression_tentée);
        déclaration_erreur->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
        ajoute_expression(déclaration_erreur);
        auto référence_erreur = assem->crée_référence_déclaration(lexème, déclaration_erreur);

        /* Variable qui détiendra la valeur non-erreur. Nous devons l'initialiser à zéro, car il se
         * peut que la fonction retourne une erreur nulle (0 comme type_erreur). */
        auto déclaration_variable = NoeudDéclarationVariable::nul();
        if (!type_variable->est_type_rien()) {
            déclaration_variable = crée_déclaration_variable(lexème, type_variable, nullptr);
            déclaration_variable->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
            ajoute_expression(déclaration_variable);
        }

        auto accès_rubrique_active = assem->crée_référence_rubrique(
            lexème, référence_erreur, typeuse.type_z32, 1);

        /* si rubrique_active == erreur */
        auto indice = assem->crée_littérale_entier(
            lexème, type_erreur, indice_rubrique_erreur + 1);
        auto op = typeuse.type_z32->table_opérateurs->opérateur_egt;
        assert(op);
        auto comparaison = assem->crée_expression_binaire(
            lexème, op, accès_rubrique_active, indice);

        auto branche = assem->crée_si(lexème, comparaison);
        ajoute_expression(branche);
        auto bloc_si_erreur = assem->crée_bloc_seul(inst->lexème, inst->bloc_parent);
        branche->bloc_si_vrai = bloc_si_erreur;

        auto extrait_erreur = assem->crée_comme(lexème, référence_erreur, nullptr);
        extrait_erreur->type = type_erreur;
        extrait_erreur->transformation = {TypeTransformation::EXTRAIT_UNION, type_erreur};
        extrait_erreur->transformation.indice_rubrique = indice_rubrique_erreur;
        extrait_erreur->drapeaux |= DrapeauxNoeud::TRANSTYPAGE_IMPLICITE;

        auto déclaration_résultat = NoeudDéclarationVariable::nul();
        if (inst->expression_piégée == nullptr) {
            déclaration_résultat = crée_déclaration_variable(lexème, type_erreur, extrait_erreur);
            déclaration_résultat->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
            bloc_si_erreur->ajoute_expression(déclaration_résultat);
        }
        else {
            auto déclaration_piège = inst->expression_piégée->comme_référence_déclaration()
                                         ->déclaration_référée->comme_déclaration_variable();
            déclaration_résultat = déclaration_piège;
            déclaration_piège->expression = extrait_erreur;
            bloc_si_erreur->expressions->ajoute_au_début(déclaration_piège);
        }

        auto référence_résultat = assem->crée_référence_déclaration(lexème, déclaration_résultat);

        /* Même code que pour type_erreur plus haut. */
        auto zéro = assem->crée_littérale_entier(lexème, type_erreur, 0);
        op = type_erreur->table_opérateurs->opérateur_dif;
        assert(op);
        comparaison = assem->crée_expression_binaire(lexème, op, référence_résultat, zéro);

        auto branche_si_erreur = assem->crée_si(lexème, comparaison);
        bloc_si_erreur->ajoute_expression(branche_si_erreur);

        if (inst->expression_piégée == nullptr) {
            /* piége nonatteignable -> panique */
            auto bloc = assem->crée_bloc_seul(inst->lexème, bloc_si_erreur->bloc_parent);
            branche_si_erreur->bloc_si_vrai = bloc;

            auto panique = espace->interface_kuri->decl_panique_erreur;
            assert(panique);

            auto appel = assem->crée_appel(inst->lexème, panique, typeuse.type_rien);
            bloc->ajoute_expression(appel);
        }
        else {
            branche_si_erreur->bloc_si_vrai = inst->bloc;
        }

        if (!type_variable->est_type_rien()) {
            auto bloc_si_pas_erreur = assem->crée_bloc_seul(inst->lexème, inst->bloc_parent);
            branche->bloc_si_faux = bloc_si_pas_erreur;

            auto extrait_variable = assem->crée_comme(lexème, référence_erreur, nullptr);
            extrait_variable->type = type_variable;
            extrait_variable->transformation = {TypeTransformation::EXTRAIT_UNION, type_variable};
            extrait_variable->transformation.indice_rubrique = indice_rubrique_variable;
            extrait_variable->drapeaux |= DrapeauxNoeud::TRANSTYPAGE_IMPLICITE;

            auto référence_variable = assem->crée_référence_déclaration(lexème,
                                                                        déclaration_variable);
            auto init_variable = assem->crée_assignation_variable(
                lexème, référence_variable, extrait_variable);
            bloc_si_pas_erreur->ajoute_expression(init_variable);
            inst->substitution = référence_variable;
        }

        return inst->substitution;
    }

    return inst;
}

NoeudExpression *Simplificatrice::simplifie_assignation_logique(
    NoeudExpressionAssignationLogique *logique)
{
    auto gauche = logique->opérande_gauche;
    auto droite = logique->opérande_droite;

    simplifie(gauche);

    auto bloc_parent = logique->bloc_parent;
    auto const lexème = logique->lexème;
    auto inst_si = (lexème->genre == GenreLexème::BARRE_BARRE_ÉGAL) ?
                       assem->crée_saufsi(lexème, gauche) :
                       assem->crée_si(lexème, gauche);

    auto bloc = assem->crée_bloc_seul(lexème, bloc_parent);
    inst_si->bloc_si_vrai = bloc;

    auto assignation = assem->crée_assignation_variable(lexème, gauche, droite);
    bloc->ajoute_expression(assignation);

    /* Simplifie le nouveau bloc, et non juste l'opérande droite, afin que les expressions générées
     * par la simplification de ladite opérande s'y retrouve. */
    simplifie(bloc);

    logique->substitution = inst_si;
    return inst_si;
}

NoeudExpression *Simplificatrice::simplifie_construction_union(
    NoeudExpressionConstructionStructure *construction)
{
    auto const lexème = construction->lexème;
    auto type_union = construction->type->comme_type_union();

    if (construction->paramètres_résolus.est_vide()) {
        /* Initialise à zéro. */

        auto decl_position = crée_déclaration_variable(lexème, type_union, &non_initialisation);
        decl_position->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
        auto ref_position = assem->crée_référence_déclaration(decl_position->lexème,
                                                              decl_position);

        ajoute_expression(decl_position);

        auto appel = crée_appel_fonction_init(lexème, ref_position);
        ajoute_expression(appel);

        construction->substitution = ref_position;
        return ref_position;
    }

    auto indice_rubrique = 0u;
    auto expression_initialisation = NoeudExpression::nul();

    POUR (construction->paramètres_résolus) {
        if (it != nullptr) {
            expression_initialisation = it;
            break;
        }

        indice_rubrique += 1;
    }

    assert(expression_initialisation);

    /* Nous devons transtyper l'expression, la RI s'occupera d'initialiser la rubrique implicite en
     * cas d'union sûre. */
    auto comme = assem->crée_comme(lexème, expression_initialisation, nullptr);
    comme->type = type_union;
    comme->drapeaux |= DrapeauxNoeud::TRANSTYPAGE_IMPLICITE;
    comme->transformation = {TypeTransformation::CONSTRUIS_UNION, type_union, indice_rubrique};

    construction->substitution = comme;
    return comme;
}

void Simplificatrice::simplifie_position_code_source(NoeudDirectiveIntrospection *directive)
{
    auto const lexème = directive->lexème;
    const NoeudExpression *site = m_site_pour_position_code_source ?
                                      static_cast<const NoeudExpression *>(
                                          m_site_pour_position_code_source) :
                                      static_cast<const NoeudExpression *>(directive);
    auto const lexème_site = site->lexème;

    auto &compilatrice = espace->compilatrice();

    /* Création des valeurs pour chaque rubrique. */

    /* PositionCodeSource.fichier
     * À FAIRE : sécurité, n'utilise pas le chemin, mais détermine une manière fiable et robuste
     * d'obtenir le fichier, utiliser simplement le nom n'est pas fiable (d'autres fichiers du même
     * nom dans le module). */
    auto const fichier = espace->fichier(lexème_site->fichier);
    auto valeur_chemin_fichier = assem->crée_littérale_chaine(lexème);
    valeur_chemin_fichier->drapeaux |= DrapeauxNoeud::LEXÈME_EST_RÉUTILISÉ_POUR_SUBSTITUTION;
    valeur_chemin_fichier->valeur = compilatrice.gérante_chaine->ajoute_chaine(fichier->chemin());
    valeur_chemin_fichier->type = typeuse.type_chaine;

    /* PositionCodeSource.fonction */
    auto nom_fonction = kuri::chaine_statique("");
    if (fonction_courante && fonction_courante->ident) {
        nom_fonction = fonction_courante->ident->nom;
    }

    auto valeur_nom_fonction = assem->crée_littérale_chaine(lexème);
    valeur_nom_fonction->drapeaux |= DrapeauxNoeud::LEXÈME_EST_RÉUTILISÉ_POUR_SUBSTITUTION;
    valeur_nom_fonction->valeur = compilatrice.gérante_chaine->ajoute_chaine(nom_fonction);
    valeur_nom_fonction->type = typeuse.type_chaine;

    /* PositionCodeSource.ligne */
    auto pos = position_lexème(*lexème_site);
    auto valeur_ligne = assem->crée_littérale_entier(
        lexème, typeuse.type_z32, static_cast<unsigned>(pos.numéro_ligne));

    /* PositionCodeSource.colonne */
    auto valeur_colonne = assem->crée_littérale_entier(
        lexème, typeuse.type_z32, static_cast<unsigned>(pos.pos));

    /* Création d'une temporaire et assignation des rubriques. */

    auto const type_position_code_source = typeuse.type_position_code_source;
    auto decl_position = crée_déclaration_variable(
        lexème, type_position_code_source, &non_initialisation);
    decl_position->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
    auto ref_position = assem->crée_référence_déclaration(decl_position->lexème, decl_position);

    auto ref_rubrique_fichier = assem->crée_référence_rubrique(
        lexème, ref_position, typeuse.type_chaine, 0);
    auto ref_rubrique_fonction = assem->crée_référence_rubrique(
        lexème, ref_position, typeuse.type_chaine, 1);
    auto ref_rubrique_ligne = assem->crée_référence_rubrique(
        lexème, ref_position, typeuse.type_z32, 2);
    auto ref_rubrique_colonne = assem->crée_référence_rubrique(
        lexème, ref_position, typeuse.type_z32, 3);

    NoeudExpression *couples_ref_rubrique_expression[4][2] = {
        {ref_rubrique_fichier, valeur_chemin_fichier},
        {ref_rubrique_fonction, valeur_nom_fonction},
        {ref_rubrique_ligne, valeur_ligne},
        {ref_rubrique_colonne, valeur_colonne},
    };

    ajoute_expression(decl_position);

    for (auto couple : couples_ref_rubrique_expression) {
        auto assign = assem->crée_assignation_variable(lexème, couple[0], couple[1]);
        ajoute_expression(assign);
    }

    directive->substitution = ref_position;
}

NoeudExpressionRéférence *Simplificatrice::génère_simplification_construction_structure(
    NoeudExpressionAppel *construction, TypeStructure *type_struct)
{
    auto const lexème = construction->lexème;
    auto déclaration = crée_déclaration_variable(lexème, type_struct, &non_initialisation);
    déclaration->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
    auto référence = assem->crée_référence_déclaration(déclaration->lexème, déclaration);

    ajoute_expression(déclaration);

    POUR_INDICE (construction->paramètres_résolus) {
        const auto &rubrique = type_struct->rubriques[indice_it];

        if ((rubrique.drapeaux & RubriqueTypeComposé::EST_CONSTANTE) != 0) {
            continue;
        }

        if (rubrique.drapeaux & RubriqueTypeComposé::PROVIENT_D_UN_EMPOI) {
            if (it == nullptr || (!rubrique.expression_initialisation_est_spéciale() &&
                                  it == rubrique.expression_valeur_défaut)) {
                /* La rubrique de base ayant ajouté ce rubrique est également initialisé, il est
                 * donc inutile ce rubrique s'il n'y a pas d'expression pour lui. */
                continue;
            }

            auto ref_rubrique = crée_référence_pour_rubrique_employé(
                assem, lexème, référence, type_struct, rubrique);
            auto assign = assem->crée_assignation_variable(lexème, ref_rubrique, it);
            ajoute_expression(assign);
            continue;
        }

        auto type_rubrique = rubrique.type;
        auto ref_rubrique = assem->crée_référence_rubrique(
            lexème, référence, type_rubrique, indice_it);

        if (it != nullptr) {
            auto assign = assem->crée_assignation_variable(lexème, ref_rubrique, it);
            ajoute_expression(assign);
        }
        else {
            auto appel = crée_appel_fonction_init(lexème, ref_rubrique);
            ajoute_expression(appel);
        }
    }

    return référence;
}

NoeudExpression *Simplificatrice::simplifie_construction_structure_impl(
    NoeudExpressionConstructionStructure *construction)
{
    auto const type_struct = construction->type->comme_type_structure();
    auto ref_struct = génère_simplification_construction_structure(construction, type_struct);
    construction->substitution = ref_struct;
    return ref_struct;
}

NoeudExpression *Simplificatrice::simplifie_construction_opaque_depuis_structure(
    NoeudExpressionAppel *appel)
{
    auto const lexème = appel->lexème;
    auto type_opaque = appel->type->comme_type_opaque();
    auto type_struct =
        const_cast<Type *>(donne_type_opacifié_racine(type_opaque))->comme_type_structure();

    auto ref_struct = génère_simplification_construction_structure(appel, type_struct);

    /* ref_opaque := ref_struct comme TypeOpaque */
    auto comme = crée_comme_type_cible(appel->lexème, ref_struct, type_opaque);

    auto decl_opaque = crée_déclaration_variable(lexème, type_opaque, comme);
    decl_opaque->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
    auto ref_opaque = assem->crée_référence_déclaration(decl_opaque->lexème, decl_opaque);
    ajoute_expression(decl_opaque);

    appel->substitution = ref_opaque;
    return ref_opaque;
}

/**
 * Trouve la rubrique de \a type_composé ayant ajouté via `empl base: ...` la \a decl_employée et
 * retourne son #InformationRubriqueTypeComposé. */
static std::optional<InformationRubriqueTypeComposé> trouve_information_rubrique_ayant_ajouté_decl(
    TypeComposé *type_composé, NoeudDéclarationSymbole *decl_employée)
{
    auto info_rubrique = donne_rubrique_pour_type(type_composé, decl_employée->type);
    if (!info_rubrique) {
        return {};
    }

    if (!info_rubrique->rubrique.est_un_emploi()) {
        return {};
    }

    return info_rubrique;
}

/**
 * Trouve la rubrique de \a type_composé ayant pour nom le \a nom donné et
 * retourne son #InformationRubriqueTypeComposé. */
static std::optional<InformationRubriqueTypeComposé> trouve_information_rubrique_ajouté_par_emploi(
    TypeComposé *type_composé, IdentifiantCode *nom)
{
    return donne_rubrique_pour_nom(type_composé, nom);
}

/**
 * Construit la hiérarchie des structures employées par \a type_composé jusqu'à la structure
 * employée ayant ajoutée \a rubrique à \a type_composé.
 * Le résultat contiendra une #InformationRubriqueTypeComposé pour chaque rubrique employé de
 * chaque structure rencontrée + la rubrique de la structure à l'origine de la rubrique ajouté par
 * emploi.
 *
 * Par exemple, pour :
 *
 * Struct1 :: struct {
 *    x: z32
 * }
 *
 * Struct2 :: struct {
 *    empl base1: Struct1
 * }
 *
 * Struct3 :: struct {
 *    empl base2: Struct2
 * }
 *
 * Struct4 :: struct {
 *    empl base3: Struct3
 * }
 *
 * Retourne :
 * - base3
 * - base2
 * - base1
 * - x
 */
static kuri::tableau<InformationRubriqueTypeComposé, int> trouve_hiérarchie_emploi_rubrique(
    TypeComposé *type_composé, RubriqueTypeComposé const &rubrique)
{
    kuri::tableau<InformationRubriqueTypeComposé, int> hiérarchie;

    auto type_composé_courant = type_composé;
    auto rubrique_courant = rubrique;

    while (true) {
        auto decl_rubrique = rubrique_courant.decl->comme_déclaration_variable();
        auto decl_employée = decl_rubrique->déclaration_vient_d_un_emploi;
        auto info = trouve_information_rubrique_ayant_ajouté_decl(type_composé_courant,
                                                                  decl_employée);
        assert(info.has_value());

        hiérarchie.ajoute(info.value());

        auto type_employé = info->rubrique.type->comme_type_composé();
        auto info_rubrique = trouve_information_rubrique_ajouté_par_emploi(type_employé,
                                                                           rubrique_courant.nom);
        assert(info_rubrique.has_value());

        if ((info_rubrique->rubrique.drapeaux & RubriqueTypeComposé::PROVIENT_D_UN_EMPOI) == 0) {
            /* Nous sommes au bout de la hiérarchie, ajoutons la rubrique, et arrêtons. */
            hiérarchie.ajoute(info_rubrique.value());
            break;
        }

        type_composé_courant = type_employé;
        rubrique_courant = info_rubrique->rubrique;
    }

    return hiérarchie;
}

static NoeudExpression *crée_référence_pour_rubrique_employé(AssembleuseArbre *assem,
                                                             Lexème const *lexème,
                                                             NoeudExpression *expression_accédée,
                                                             TypeComposé *type_composé,
                                                             RubriqueTypeComposé const &rubrique)
{
    auto hiérarchie = trouve_hiérarchie_emploi_rubrique(type_composé, rubrique);
    auto ref_rubrique_courant = expression_accédée;

    POUR (hiérarchie) {
        auto accès_base = assem->crée_référence_rubrique(
            lexème, ref_rubrique_courant, it.rubrique.type, it.indice_rubrique);
        accès_base->ident = it.rubrique.nom;
        ref_rubrique_courant = accès_base;
    }

    assert(ref_rubrique_courant != expression_accédée);
    return ref_rubrique_courant;
}

NoeudExpression *Simplificatrice::simplifie_référence_rubrique(
    NoeudExpressionRubrique *ref_rubrique)
{
    auto const lexème = ref_rubrique->lexème;
    auto accédée = ref_rubrique->accédée;

    if (ref_rubrique->possède_drapeau(DrapeauxNoeud::ACCES_EST_ENUM_DRAPEAU)) {
        simplifie(accédée);

        // a.DRAPEAU => (a & DRAPEAU) != 0
        auto type_enum = static_cast<TypeEnum *>(ref_rubrique->type);
        auto valeur_énum = type_enum->rubriques[ref_rubrique->indice_rubrique].valeur;

        auto valeur_lit_enum = assem->crée_littérale_entier(lexème, type_enum, valeur_énum);
        auto op = type_enum->table_opérateurs->opérateur_etb;
        auto et = assem->crée_expression_binaire(lexème, op, accédée, valeur_lit_enum);

        auto zero = assem->crée_littérale_entier(lexème, type_enum, 0);
        op = type_enum->table_opérateurs->opérateur_dif;
        auto dif = assem->crée_expression_binaire(lexème, op, et, zero);

        ref_rubrique->substitution = dif;
        return ref_rubrique;
    }

    if (accédée->est_référence_déclaration()) {
        if (accédée->comme_référence_déclaration()
                ->déclaration_référée->est_déclaration_module()) {
            ref_rubrique->substitution = assem->crée_référence_déclaration(
                lexème, ref_rubrique->déclaration_référée);
            simplifie(ref_rubrique->substitution);
            return ref_rubrique;
        }
    }

    auto type_accédé = donne_type_accédé_effectif(accédée->type);

    if (type_accédé->est_type_type_de_données()) {
        auto type_de_données = type_accédé->comme_type_type_de_données();
        if (type_de_données->type_connu != nullptr) {
            type_accédé = type_de_données->type_connu;
        }
    }

    if (type_accédé->est_type_tableau_fixe() && lexème->ident == ID::données) {
        /* Transforme en *accédée[0]. */
        auto type_tableau_fixe = type_accédé->comme_type_tableau_fixe();
        auto zéro = assem->crée_littérale_entier(accédée->lexème, typeuse.type_z64, 0);
        auto indexage = assem->crée_indexage(accédée->lexème, accédée, zéro, true);
        indexage->type = type_tableau_fixe->type_pointé;

        auto prise_adresse = assem->crée_prise_adresse(accédée->lexème, indexage);
        prise_adresse->type = typeuse.type_pointeur_pour(type_tableau_fixe->type_pointé, false);

        ref_rubrique->substitution = prise_adresse;
        simplifie(ref_rubrique->accédée);
        return ref_rubrique;
    }

    auto type_composé = type_accédé->comme_type_composé();
    auto &rubrique = type_composé->rubriques[ref_rubrique->indice_rubrique];

    if (rubrique.est_constant()) {
        if (!rubrique.expression_valeur_défaut) {
            /* Les rubriques provenant d'une monomorphisation n'ont pas d'expression. */
            if (rubrique.type->est_type_type_de_données()) {
                ref_rubrique->substitution = assem->crée_référence_type(lexème, rubrique.type);
                return ref_rubrique;
            }

            if (!rubrique.decl) {
                ref_rubrique->substitution = assem->crée_littérale_entier(
                    lexème, rubrique.type, rubrique.valeur);
                return ref_rubrique;
            }

            auto valeur = rubrique.decl->comme_déclaration_constante()->valeur_expression;

            if (valeur.est_booléenne()) {
                ref_rubrique->substitution = assem->crée_littérale_bool(
                    lexème, typeuse.type_bool, valeur.booléenne());
            }
            else if (valeur.est_chaine()) {
                ref_rubrique->substitution = valeur.chaine();
            }
            else if (valeur.est_entière()) {
                ref_rubrique->substitution = assem->crée_littérale_entier(
                    lexème, rubrique.type, uint64_t(valeur.entière()));
            }
            else if (valeur.est_fonction()) {
                ref_rubrique->substitution = assem->crée_référence_déclaration(lexème,
                                                                               valeur.fonction());
            }
            else if (valeur.est_réelle()) {
                ref_rubrique->substitution = assem->crée_littérale_réel(
                    lexème, rubrique.type, valeur.réelle());
            }
            else if (valeur.est_tableau_fixe()) {
                ref_rubrique->substitution = valeur.tableau_fixe();
            }
            else if (valeur.est_type()) {
                ref_rubrique->substitution = assem->crée_référence_type(lexème, valeur.type());
            }
            else {
                assert_rappel(false, [&]() {
                    dbg() << "La valeur de l'expression de la rubrique constant est invalide\n";
                });
            }

            return ref_rubrique;
        }

        auto expression = rubrique.expression_valeur_défaut;
        if (!expression->est_entête_fonction()) {
            simplifie(rubrique.expression_valeur_défaut);
        }
        else {
            auto référence = assem->crée_référence_déclaration(
                expression->lexème, expression->comme_entête_fonction());
            expression = référence;
        }

        ref_rubrique->substitution = expression;
        if (ref_rubrique->substitution->type->est_type_entier_constant()) {
            ref_rubrique->substitution->type = rubrique.type;
        }
        return ref_rubrique;
    }

    if (rubrique.drapeaux & RubriqueTypeComposé::PROVIENT_D_UN_EMPOI) {
        /* Transforme x.y en x.base.y. */
        ref_rubrique->substitution = crée_référence_pour_rubrique_employé(
            assem, lexème, ref_rubrique->accédée, type_composé, rubrique);
    }

    /* Pour les appels de fonctions ou les accès après des parenthèse (p.e. (x comme *TypeBase).y).
     */
    simplifie(ref_rubrique->accédée);
    return ref_rubrique;
}

NoeudExpression *Simplificatrice::simplifie_référence_conditionnelle(
    NoeudRéférenceConditionnelle *référence)
{
    /*
        a?.x devient :
        temp := <valeur défaut du type>
        si a {
            temp = a.x
        }
        temp;
    */

    auto const lexème = référence->lexème;
    auto accédée = référence->accédée;

    auto type_accédé = donne_type_accédé_effectif(accédée->type);
    auto type_composé = type_accédé->comme_type_composé();
    auto &rubrique = type_composé->rubriques[référence->indice_rubrique];

    auto temporaire = crée_déclaration_variable(lexème, rubrique.type, nullptr);
    temporaire->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
    auto ref_temporaire = assem->crée_référence_déclaration(temporaire->lexème, temporaire);

    ajoute_expression(temporaire);

    auto valeur_nulle = assem->crée_littérale_nul(lexème);
    valeur_nulle->type = accédée->type;

    espace->opérateurs->ajoute_opérateurs_basiques_au_besoin(typeuse, accédée->type);
    auto table_opérateurs = espace->opérateurs->donne_ou_crée_table_opérateurs(accédée->type);

    auto test = assem->crée_expression_binaire(
        lexème, table_opérateurs->opérateur_dif, accédée, valeur_nulle);

    auto instruction_si = assem->crée_si(lexème, GenreNoeud::INSTRUCTION_SI);
    instruction_si->condition = test;

    ajoute_expression(instruction_si);

    auto bloc = assem->crée_bloc_seul(lexème, référence->bloc_parent);
    instruction_si->bloc_si_vrai = bloc;

    auto référence_rubrique = assem->crée_référence_rubrique(lexème, accédée);
    référence_rubrique->indice_rubrique = référence->indice_rubrique;
    référence_rubrique->type = référence->type;

    auto assignation = assem->crée_assignation_variable(
        lexème, ref_temporaire, référence_rubrique);
    bloc->ajoute_expression(assignation);

    /*
      si droite

        a?.x
        temp := nul
        si a {
            temp = a.x
        }
     */

    simplifie(référence->accédée);

    référence->substitution = ref_temporaire;

    return ref_temporaire;
}

NoeudExpression *Simplificatrice::simplifie_assignation_énum_drapeau(NoeudExpression *var,
                                                                     NoeudExpression *expression)
{
    auto lexème = var->lexème;
    auto ref_rubrique = var->comme_référence_rubrique();

    // À FAIRE : référence
    // Nous prenons ref_rubrique->accédée directement car ce ne sera pas
    // simplifié, et qu'il faut prendre en compte les accés d'accés, les
    // expressions entre parenthèses, etc. Donc faire ceci est plus simple.
    auto nouvelle_ref = ref_rubrique->accédée;
    var->substitution = nouvelle_ref;

    /* Crée la conjonction d'un drapeau avec la variable (a | DRAPEAU) */
    auto crée_conjonction_drapeau =
        [&](NoeudExpression *ref_variable, TypeEnum *type_enum, uint64_t valeur_énum) {
            auto valeur_lit_enum = assem->crée_littérale_entier(lexème, type_enum, valeur_énum);
            auto op = type_enum->table_opérateurs->opérateur_oub;
            return assem->crée_expression_binaire(var->lexème, op, ref_variable, valeur_lit_enum);
        };

    /* Crée la disjonction d'un drapeau avec la variable (a & ~DRAPEAU) */
    auto crée_disjonction_drapeau =
        [&](NoeudExpression *ref_variable, TypeEnum *type_enum, uint64_t valeur_énum) {
            auto valeur_lit_enum = assem->crée_littérale_entier(lexème, type_enum, ~valeur_énum);
            auto op = type_enum->table_opérateurs->opérateur_etb;
            return assem->crée_expression_binaire(var->lexème, op, ref_variable, valeur_lit_enum);
        };

    auto type_énum = static_cast<TypeEnum *>(ref_rubrique->type);
    auto valeur_énum = type_énum->rubriques[ref_rubrique->indice_rubrique].valeur;

    if (expression->est_littérale_bool()) {
        /* Nous avons une expression littérale, donc nous pouvons choisir la bonne instruction. */
        if (expression->comme_littérale_bool()->valeur) {
            // a.DRAPEAU = vrai -> a = a | DRAPEAU
            return crée_conjonction_drapeau(nouvelle_ref, type_énum, valeur_énum);
        }
        // a.DRAPEAU = faux -> a = a & ~DRAPEAU
        return crée_disjonction_drapeau(nouvelle_ref, type_énum, valeur_énum);
    }

    /* Transforme en une expression « ternaire » sans branche (similaire à a = b ? v1 : v2 en
     * C/C++) :
     * v1 = (a | DRAPEAU)
     * v2 = (a & ~DRAPEAU)
     */

    auto v1 = crée_conjonction_drapeau(nouvelle_ref, type_énum, valeur_énum);
    auto v2 = crée_disjonction_drapeau(nouvelle_ref, type_énum, valeur_énum);

    simplifie(expression);
    auto ref_b = expression->substitution ? expression->substitution : expression;

    auto sélection = assem->crée_sélection(var->lexème, ref_b, v1, v2);
    sélection->type = type_énum;
    return sélection;
}

NoeudExpression *Simplificatrice::simplifie_opérateur_binaire(NoeudExpressionBinaire *expr_bin,
                                                              bool pour_opérande)
{
    if (expr_bin->op->est_basique) {
        // À FAIRE : fait persister les pivots jusque dans les coulisses.
        auto genre = expr_bin->op->genre;
        if (est_pivot(genre)) {
            auto lexème = expr_bin->lexème;
            auto type_résultat = expr_bin->type;
            auto table = type_résultat->table_opérateurs;
            auto op_décalage1 = table->opérateur_dcg;
            auto op_décalage2 = table->opérateur_dcd;
            if (genre == OpérateurBinaire::Genre::Pivote_Droite) {
                op_décalage1 = table->opérateur_dcd;
                op_décalage2 = table->opérateur_dcg;
            }

            auto op_moins = table->opérateur_sst;
            auto op_conj = table->opérateur_oub;
            auto op_disj = table->opérateur_etb;

            auto bits = type_résultat->taille_octet * 8;
            auto bits_moins_un = bits - 1;

            // b = (b & bits_moins_un) comme type_résultat
            // (a décalage1 b) | (a décalage2 (bits - b));

            auto a = expr_bin->opérande_gauche;
            auto b = expr_bin->opérande_droite;

            auto conj = assem->crée_expression_binaire(
                lexème, op_disj, b, assem->crée_littérale_entier(lexème, b->type, bits_moins_un));

            auto comme = assem->crée_comme(lexème, conj, nullptr);
            comme->type = type_résultat;
            comme->transformation = {TypeTransformation::CONVERTIS_VERS_TYPE_CIBLE, type_résultat};

            auto temporaire = crée_déclaration_variable(lexème, type_résultat, comme);
            temporaire->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
            ajoute_expression(temporaire);
            auto ref_temporaire = assem->crée_référence_déclaration(temporaire->lexème,
                                                                    temporaire);

            b = ref_temporaire;

            auto gauche = assem->crée_expression_binaire(lexème, op_décalage1, a, b);

            auto bits_moins_b = assem->crée_expression_binaire(
                lexème, op_moins, assem->crée_littérale_entier(lexème, type_résultat, bits), b);
            auto droite = assem->crée_expression_binaire(lexème, op_décalage2, a, bits_moins_b);

            auto résultat = assem->crée_expression_binaire(lexème, op_conj, gauche, droite);

            return résultat;
        }

        if (!pour_opérande) {
            return nullptr;
        }

        /* Crée une nouvelle expression binaire afin d'éviter les dépassements de piles car
         * sinon la substitution serait toujours réévaluée lors de l'évaluation de l'expression
         * d'assignation. */
        return assem->crée_expression_binaire(
            expr_bin->lexème, expr_bin->op, expr_bin->opérande_gauche, expr_bin->opérande_droite);
    }

    auto opérande_gauche = expr_bin->opérande_gauche;
    auto opérande_droite = expr_bin->opérande_droite;
    if (expr_bin->permute_opérandes) {
        std::swap(opérande_gauche, opérande_droite);
    }

    if (expr_bin->op->est_assignation_composée) {
        // Nous devons prendre l'adresse de l'opérande gauche.
        auto prise_adresse = crée_prise_adresse(assem,
                                                opérande_gauche->lexème,
                                                opérande_gauche,
                                                typeuse.type_pointeur_pour(opérande_gauche->type));
        opérande_gauche = prise_adresse;
    }

    auto appel = assem->crée_appel(
        expr_bin->lexème, expr_bin->op->decl, expr_bin->op->type_résultat);

    appel->paramètres_résolus.ajoute(opérande_gauche);
    appel->paramètres_résolus.ajoute(opérande_droite);

    return appel;
}

NoeudExpression *Simplificatrice::simplifie_arithmétique_pointeur(NoeudExpressionBinaire *expr_bin)
{
    auto comme_type = [&](NoeudExpression *expr_ptr, Type *type) {
        auto comme = assem->crée_comme(expr_ptr->lexème, expr_ptr, nullptr);
        comme->type = type;
        comme->transformation = {TypeTransformation::POINTEUR_VERS_ENTIER, type};
        return comme;
    };

    auto type1 = expr_bin->opérande_gauche->type;
    auto type2 = expr_bin->opérande_droite->type;

    // ptr - ptr => (ptr comme z64 - ptr comme z64) / taille_de(type_pointé)
    if (type1->est_type_pointeur() && type2->est_type_pointeur()) {
        auto type_pointeur_vers_entier = typeuse.type_pointeur_vers_entier;
        auto soustraction = assem->crée_expression_binaire(
            expr_bin->lexème,
            type_pointeur_vers_entier->table_opérateurs->opérateur_sst,
            comme_type(expr_bin->opérande_gauche, type_pointeur_vers_entier),
            comme_type(expr_bin->opérande_droite, type_pointeur_vers_entier));

        auto substitution = soustraction;

        auto type_pointé = type2->comme_type_pointeur()->type_pointé;
        if (type_pointé->taille_octet != 1) {
            auto taille_de = assem->crée_littérale_entier(expr_bin->lexème,
                                                          type_pointeur_vers_entier,
                                                          std::max(type_pointé->taille_octet, 1u));

            substitution = assem->crée_expression_binaire(
                expr_bin->lexème,
                type_pointeur_vers_entier->table_opérateurs->opérateur_div,
                soustraction,
                taille_de);
        }

        expr_bin->substitution = substitution;
    }
    else {
        Type *type_entier = Type::nul();
        Type *type_pointeur = Type::nul();

        NoeudExpression *expr_entier = nullptr;
        NoeudExpression *expr_pointeur = nullptr;

        // ent + ptr => (ptr comme type_entier + ent * taille_de(type_pointé)) comme type_ptr
        if (est_type_entier(type1)) {
            type_entier = type1;
            type_pointeur = type2;
            expr_entier = expr_bin->opérande_gauche;
            expr_pointeur = expr_bin->opérande_droite;
        }
        // ptr - ent => (ptr comme type_entier - ent * taille_de(type_pointé)) comme type_ptr
        // ptr + ent => (ptr comme type_entier + ent * taille_de(type_pointé)) comme type_ptr
        else if (est_type_entier(type2)) {
            type_entier = type2;
            type_pointeur = type1;
            expr_entier = expr_bin->opérande_droite;
            expr_pointeur = expr_bin->opérande_gauche;
        }

        auto opérande = expr_entier;

        auto type_pointé = type_pointeur->comme_type_pointeur()->type_pointé;
        if (type_pointé->taille_octet != 1) {
            auto taille_de = assem->crée_littérale_entier(
                expr_entier->lexème, type_entier, std::max(type_pointé->taille_octet, 1u));
            opérande = assem->crée_expression_binaire(expr_entier->lexème,
                                                      type_entier->table_opérateurs->opérateur_mul,
                                                      expr_entier,
                                                      taille_de);
        }

        OpérateurBinaire *op_arithm = nullptr;

        if (expr_bin->lexème->genre == GenreLexème::MOINS ||
            expr_bin->lexème->genre == GenreLexème::MOINS_ÉGAL) {
            op_arithm = type_entier->table_opérateurs->opérateur_sst;
        }
        else if (expr_bin->lexème->genre == GenreLexème::PLUS ||
                 expr_bin->lexème->genre == GenreLexème::PLUS_ÉGAL) {
            op_arithm = type_entier->table_opérateurs->opérateur_ajt;
        }

        auto arithm = assem->crée_expression_binaire(
            expr_bin->lexème, op_arithm, comme_type(expr_pointeur, type_entier), opérande);

        auto comme_pointeur = assem->crée_comme(expr_bin->lexème, arithm, nullptr);
        comme_pointeur->type = type_pointeur;
        comme_pointeur->transformation = {TypeTransformation::ENTIER_VERS_POINTEUR, type_pointeur};

        expr_bin->substitution = comme_pointeur;
    }

    if (expr_bin->possède_drapeau(DrapeauxNoeud::EST_ASSIGNATION_COMPOSEE)) {
        expr_bin->substitution = assem->crée_assignation_variable(
            expr_bin->lexème, expr_bin->opérande_gauche, expr_bin->substitution);
    }

    return expr_bin;
}

static NoeudExpression *est_bloc_avec_une_seule_expression_simple(NoeudExpression const *noeud)
{
    if (!noeud || !noeud->est_bloc()) {
        return nullptr;
    }

    auto bloc = noeud->comme_bloc();
    if (bloc->expressions->taille() != 1) {
        return nullptr;
    }

    auto expression = bloc->expressions->a(0);
    expression = expression->substitution ? expression->substitution : expression;

    /* À FAIRE : considère plus de cas, mais il faudra détecter les dérérérencement de pointeur et
     * les divisions par zéro. */
    switch (expression->genre) {
        case GenreNoeud::EXPRESSION_LITTÉRALE_BOOLÉEN:
        case GenreNoeud::EXPRESSION_LITTÉRALE_NOMBRE_ENTIER:
        case GenreNoeud::EXPRESSION_LITTÉRALE_NOMBRE_RÉEL:
        case GenreNoeud::EXPRESSION_LITTÉRALE_CHAINE:
        case GenreNoeud::EXPRESSION_LITTÉRALE_CARACTÈRE:
        case GenreNoeud::EXPRESSION_LITTÉRALE_NUL:
        case GenreNoeud::EXPRESSION_RÉFÉRENCE_DÉCLARATION:
        {
            break;
        }
        default:
        {
            return nullptr;
        }
    }

    return expression;
}

static NoeudExpressionSélection *peut_être_compilée_avec_sélection(NoeudSi *inst_si,
                                                                   AssembleuseArbre *assem)
{
    auto si_vrai = est_bloc_avec_une_seule_expression_simple(inst_si->bloc_si_vrai);
    if (!si_vrai) {
        return nullptr;
    }
    auto si_faux = est_bloc_avec_une_seule_expression_simple(inst_si->bloc_si_faux);
    if (!si_faux) {
        return nullptr;
    }

    auto condition = inst_si->condition;
    if (condition->est_expression_logique()) {
        /* Nous ignorons les expressions logiques car elles doivent être compilées différements
         * lorsque dans une condition de « si ». */
        return nullptr;
    }

    condition = condition->substitution ? condition->substitution : condition;
    if (!condition->type->est_type_bool()) {
        /* À FAIRE : canonicalisation des tests de types non booléens. */
        return nullptr;
    }

    auto résultat = assem->crée_sélection(inst_si->lexème, inst_si->condition, si_vrai, si_faux);
    résultat->type = inst_si->type;
    return résultat;
}

NoeudExpression *Simplificatrice::simplifie_instruction_si(NoeudSi *inst_si)
{
    simplifie(inst_si->condition);
    simplifie(inst_si->bloc_si_vrai);
    simplifie(inst_si->bloc_si_faux);

    if (!inst_si->possède_drapeau(PositionCodeNoeud::DROITE_ASSIGNATION)) {
        return inst_si;
    }

    if (auto sélection = peut_être_compilée_avec_sélection(inst_si, assem)) {
        inst_si->substitution = sélection;
        return sélection;
    }

    /* Transforme :
     *     x := si y { z } sinon { w }
     * en :
     *     decl := ---
     *     si y { decl = z } sinon { decl = w }
     *     x := decl
     */

    NoeudExpression *initialisation = nullptr;
    if (inst_si->expression_est_complète) {
        /* Évite d'initialiser si l'expression est complète. */
        initialisation = &non_initialisation;
    }

    auto decl_temp = crée_déclaration_variable(inst_si->lexème, inst_si->type, initialisation);
    decl_temp->drapeaux |= DrapeauxNoeud::EST_UTILISEE;
    auto ref_temp = assem->crée_référence_déclaration(inst_si->lexème, decl_temp);

    auto nouveau_si = assem->crée_si(inst_si->lexème, inst_si->genre);
    nouveau_si->condition = inst_si->condition;
    nouveau_si->bloc_si_vrai = inst_si->bloc_si_vrai;
    nouveau_si->bloc_si_faux = inst_si->bloc_si_faux;

    corrige_bloc_pour_assignation(nouveau_si->bloc_si_vrai, ref_temp);
    corrige_bloc_pour_assignation(nouveau_si->bloc_si_faux, ref_temp);

    ajoute_expression(decl_temp);
    ajoute_expression(nouveau_si);

    inst_si->substitution = ref_temp;
    return ref_temp;
}

static uint64_t valeur_énum(TypeEnum *type_énum, IdentifiantCode *ident)
{
    auto indice_rubrique = 0;

    POUR (*type_énum->bloc->rubriques.verrou_lecture()) {
        if (it->ident == ident) {
            break;
        }

        indice_rubrique += 1;
    }

    return type_énum->rubriques[indice_rubrique].valeur;
}

enum {
    DISCR_UNION,
    DISCR_UNION_ANONYME,
    DISCR_DEFAUT,
    DISCR_ENUM,
};

template <int N>
NoeudExpression *Simplificatrice::simplifie_discr_impl(NoeudDiscr *discr)
{
    /*

      discr x {
        a { ... }
        b, c { ... }
        sinon { ... }
      }

      si x == a {
        ...
      }
      sinon si x == b || x == c {
        ...
      }
      sinon {
        ...
      }

     */

    static const Lexème lexème_ou = {",", {}, GenreLexème::BARRE_BARRE, 0, 0, 0};

    auto la_discriminée = discr->expression_discriminée;
    simplifie(la_discriminée);

    auto decl_variable = crée_déclaration_variable(
        la_discriminée->lexème, la_discriminée->type, la_discriminée);
    decl_variable->drapeaux |= DrapeauxNoeud::EST_UTILISEE;

    ajoute_expression(decl_variable);

    auto ref_decl = assem->crée_référence_déclaration(decl_variable->lexème, decl_variable);

    NoeudExpression *expression = ref_decl;

    if (N == DISCR_UNION || N == DISCR_UNION_ANONYME) {
        /* La discrimination se fait via la rubrique actif. Il faudra proprement gérer les unions
         * dans la RI. */
        expression = assem->crée_référence_rubrique(
            expression->lexème, expression, typeuse.type_z32, 1);
    }

    simplifie(discr->bloc_sinon);

    /* Nous avons une discrimination avec seulement un bloc_sinon, il est donc inutile de généré un
     * arbre. */
    if (discr->paires_discr.taille() == 0) {
        discr->substitution = discr->bloc_sinon;
        return discr->substitution;
    }

    /* Génération de l'arbre de « si ». */
    auto si_courant = assem->crée_si(discr->lexème, GenreNoeud::INSTRUCTION_SI);
    discr->substitution = si_courant;

    for (auto i = 0; i < discr->paires_discr.taille(); ++i) {
        auto &it = discr->paires_discr[i];
        auto virgule = it->expression->comme_virgule();

        /* Remplace l'expression de la variable capturée par une référence vers la variable
         * temporaire. Sinon, nous réévaluerons l'expression, ce qui en cas d'un appel créérait
         * deux appels différents. */
        if (it->variable_capturée) {
            auto init_var = it->variable_capturée->comme_déclaration_variable()->expression;
            init_var->comme_comme()->expression = ref_decl;
        }

        /* Création des comparaisons. Les expressions sont comparées avec la variable discriminée,
         * les virgules remplacées par des « || ». */
        kuri::tableau<NoeudExpressionBinaire> comparaisons;

        for (auto expr : virgule->expressions) {
            auto comparaison = NoeudExpressionBinaire();
            comparaison.lexème = discr->lexème;
            comparaison.op = discr->op;
            comparaison.opérande_gauche = expression;

            if (N == DISCR_ENUM) {
                auto valeur = valeur_énum(static_cast<TypeEnum *>(expression->type), expr->ident);
                auto constante = assem->crée_littérale_entier(
                    expr->lexème, expression->type, valeur);
                comparaison.opérande_droite = constante;
            }
            else if (N == DISCR_UNION) {
                auto const type_union = discr->expression_discriminée->type->comme_type_union();
                auto indice = donne_rubrique_pour_nom(type_union, expr->ident)->indice_rubrique;
                auto constante = assem->crée_littérale_entier(
                    expr->lexème, expression->type, static_cast<uint64_t>(indice + 1));
                comparaison.opérande_droite = constante;
            }
            else if (N == DISCR_UNION_ANONYME) {
                auto const type_union = discr->expression_discriminée->type->comme_type_union();
                auto indice = donne_rubrique_pour_nom(type_union, expr->ident)->indice_rubrique;
                auto constante = assem->crée_littérale_entier(
                    expr->lexème, expression->type, static_cast<uint64_t>(indice + 1));
                comparaison.opérande_droite = constante;
            }
            else {
                /* Cette expression est simplifiée via crée_expression_pour_op_chainee. */
                comparaison.opérande_droite = expr;
            }

            comparaisons.ajoute(comparaison);
        }

        si_courant->condition = crée_expression_pour_op_chainée(comparaisons, &lexème_ou);

        simplifie(it->bloc);
        si_courant->bloc_si_vrai = it->bloc;

        if (i != (discr->paires_discr.taille() - 1)) {
            auto si = assem->crée_si(discr->lexème, GenreNoeud::INSTRUCTION_SI);
            si_courant->bloc_si_faux = si;
            si_courant = si;
        }
    }

    /* Évitons d'ajouter un bloc vide, pour ne pas faire du travail inutile dans les étapes
     * suivantes. */
    if (discr->bloc_sinon && !discr->bloc_sinon->expressions->est_vide()) {
        si_courant->bloc_si_faux = discr->bloc_sinon;
    }

    return discr->substitution;
}

NoeudExpression *Simplificatrice::simplifie_discr(NoeudDiscr *discr)
{
    if (discr->genre == GenreNoeud::INSTRUCTION_DISCR_UNION) {
        auto const type_union = discr->expression_discriminée->type->comme_type_union();

        if (type_union->est_anonyme) {
            return simplifie_discr_impl<DISCR_UNION_ANONYME>(discr);
        }

        return simplifie_discr_impl<DISCR_UNION>(discr);
    }

    if (discr->genre == GenreNoeud::INSTRUCTION_DISCR_ÉNUM) {
        return simplifie_discr_impl<DISCR_ENUM>(discr);
    }

    return simplifie_discr_impl<DISCR_DEFAUT>(discr);
}

NoeudSi *Simplificatrice::crée_condition_boucle(NoeudExpression *inst, GenreNoeud genre_noeud)
{
    static const Lexème lexème_arrête = {",", {}, GenreLexème::ARRÊTE, 0, 0, 0};

    /* condition d'arrêt de la boucle */
    auto condition = assem->crée_si(inst->lexème, genre_noeud);
    auto bloc_si_vrai = assem->crée_bloc_seul(inst->lexème, inst->bloc_parent);

    auto arrête = assem->crée_arrête(&lexème_arrête, nullptr);
    arrête->drapeaux |= DrapeauxNoeud::EST_IMPLICITE;
    arrête->boucle_controlée = inst;
    arrête->bloc_parent = bloc_si_vrai;

    bloc_si_vrai->ajoute_expression(arrête);
    condition->bloc_si_vrai = bloc_si_vrai;

    return condition;
}

NoeudExpression *Simplificatrice::développe_macro(NoeudDéclarationEntêteFonction *macro,
                                                  kuri::tableau_statique<NoeudExpression *> params)
{
    simplifie(macro->corps->bloc);

    for (int i = 0; i < macro->params.taille(); i++) {
        auto param = macro->paramètre_entrée(i)->comme_déclaration_variable();
        ajoute_expression(param);

        simplifie(params[i]);

        auto assignation = assem->crée_assignation_variable(param->lexème, param, params[i]);
        ajoute_expression(assignation);
    }

    POUR (*macro->corps->bloc->expressions.verrou_lecture()) {
        ajoute_expression(it);
    }
    return macro;
}

/** \} */

/* ------------------------------------------------------------------------- */
/** \name Point d'entrée pour la canonicalisation.
 * \{ */

void simplifie_arbre(Contexte *contexte, NoeudExpression *arbre)
{
    assert_rappel(!arbre->possède_drapeau(DrapeauxNoeud::FUT_SIMPLIFIÉ),
                  [&]() { dbg() << nom_humainement_lisible(arbre); });
    auto simplificatrice = Simplificatrice(contexte);
    assert(contexte->assembleuse->bloc_courant() == nullptr);
    simplificatrice.simplifie(arbre);
    assert(contexte->assembleuse->bloc_courant() == nullptr);
    arbre->drapeaux |= DrapeauxNoeud::FUT_SIMPLIFIÉ;
}

/** \} */
